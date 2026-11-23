#!/usr/bin/env python3
"""
mkiso.py - ApexOS bootable CD image builder.

Writes an ISO 9660 (level 1, 8.3 names) image with Joliet long names and an
El Torito "no emulation" boot entry, without needing mkisofs/xorriso. Files with
long names (Setup-x86-64.exe) get a made-up 8.3 name in the ISO 9660 tree.

It also patches APXLDR.BIN's boot file table so the loader knows the
CD sector address and size of every boot-time file (kernel, fonts,
wallpaper, sounds ...). This plays the role of NT's boot.ini/SYSTEM
hive boot-driver list.

A bootable disc is also a "hybrid" image: its first 512 bytes (which a CD never
reads) get an MBR that starts APXLDR from the image and a partition table over
all of it, so the same .iso written to a USB drive (Rufus in DD Image mode, dd,
balenaEtcher) starts the computer too. APXLDR then reads the whole image into
memory, where the kernel finds it as the CD.

usage: mkiso.py <staging-dir> <boot-image path inside staging, or - for a data disc> <out.iso>
       [--bootfiles file1,file2,...]   (paths inside staging, kernel first)
       [--mbr APXHYB.BIN]              (the hybrid MBR for USB drives)
       [--efi BOOT/EFIBOOT.IMG]        (a FAT image with /EFI/BOOT: a UEFI El Torito entry, and an
                                        EFI System Partition on a USB drive - Milestone 28)
"""
import os, sys, struct, time

SECTOR = 2048

def both16(v): return struct.pack('<H', v) + struct.pack('>H', v)
def both32(v): return struct.pack('<I', v) + struct.pack('>I', v)

def dec_datetime(t):
    tm = time.gmtime(t)
    s = time.strftime('%Y%m%d%H%M%S', tm) + '00'
    return s.encode('ascii') + b'\x00'          # 16 digits + GMT offset

def dir_datetime(t):
    tm = time.gmtime(t)
    return bytes([tm.tm_year - 1900, tm.tm_mon, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec, 0])

def pad(b, n, fill=b' '):
    b = b[:n]
    return b + fill * (n - len(b))

OK83 = set('ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_')

def short_name(name, is_dir, taken):
    """the ISO 9660 level 1 name: the name itself when it is 8.3, otherwise a made-up one"""
    n = name.upper()
    base, dot, ext = (n, '', '') if is_dir else n.rpartition('.') if '.' in n else (n, '', '')
    clean = lambda x: ''.join(c if c in OK83 else '_' for c in x)
    b, e = clean(base), clean(ext)[:3]
    if len(b) <= 8 and b == base and e == ext and (b, e) not in taken:
        taken.add((b, e)); return b, e
    for k in range(1, 1000):
        tail = '~%d' % k
        cand = b[:8 - len(tail)] + tail
        if (cand, e) not in taken:
            taken.add((cand, e)); return cand, e
    raise SystemExit('mkiso: too many similar names: ' + name)

def iso_name(sn, is_dir):
    b, e = sn
    return b if is_dir else b + '.' + e + ';1'


class Node:
    def __init__(self, name, path, is_dir, parent=None):
        self.name = name
        self.path = path
        self.is_dir = is_dir
        self.parent = parent
        self.children = []
        self.lba = 0
        self.size = 0
        self.dirnum = 0
        self.short = ('', '')
        self.jlba = 0
        self.jsize = 0

    def ident(self):
        return iso_name(self.short, self.is_dir)

    def jident(self):
        return self.name[:64].encode('utf-16-be')


def scan(root):
    top = Node('', root, True)
    def walk(node):
        for e in sorted(os.listdir(node.path)):
            p = os.path.join(node.path, e)
            child = Node(e, p, os.path.isdir(p), node)
            if child.is_dir:
                walk(child)
            else:
                child.size = os.path.getsize(p)
            node.children.append(child)
        taken = set()
        for c in sorted(node.children, key=lambda c: (len(c.name), c.name.upper())):
            c.short = short_name(c.name, c.is_dir, taken)
        node.children.sort(key=lambda c: c.ident())
    walk(top)
    return top


def dir_record(lba, size, flags, ident_bytes, t):
    rec = bytearray()
    rec += b'\x00'                 # length (patched)
    rec += b'\x00'                 # extended attribute length
    rec += both32(lba)
    rec += both32(size)
    rec += dir_datetime(t)
    rec += bytes([flags, 0, 0])
    rec += both16(1)
    rec += bytes([len(ident_bytes)]) + ident_bytes
    if len(rec) % 2:
        rec += b'\x00'
    rec[0] = len(rec)
    return bytes(rec)


def build(staging, boot_rel, out_path, bootfiles, mbr_path=None, efi_rel=None):
    now = time.time()
    root = scan(staging)

    # breadth-first directory list (path table order)
    dirs = [root]
    i = 0
    while i < len(dirs):
        for c in dirs[i].children:
            if c.is_dir:
                dirs.append(c)
        i += 1
    # ISO requires path table sorted by level, then parent number, then name;
    # BFS over name-sorted children gives exactly that.
    for n, d in enumerate(dirs):
        d.dirnum = n + 1

    # layout
    lba = 16
    pvd_lba = lba; lba += 1
    br_lba = lba; lba += 1
    svd_lba = lba; lba += 1
    term_lba = lba; lba += 1

    # path tables
    def path_table(big, joliet=False):
        t = bytearray()
        for d in dirs:
            name = b'\x00' if d is root else (d.jident() if joliet else d.ident().encode('ascii'))
            t += bytes([len(name), 0])
            t += struct.pack('>I' if big else '<I', d.jlba if joliet else d.lba)
            pnum = 1 if d is root else d.parent.dirnum
            t += struct.pack('>H' if big else '<H', pnum)
            t += name
            if len(name) % 2:
                t += b'\x00'
        return bytes(t)

    pt_size = len(path_table(False))
    pt_sectors = (pt_size + SECTOR - 1) // SECTOR
    lpt_lba = lba; lba += pt_sectors
    mpt_lba = lba; lba += pt_sectors
    jpt_size = len(path_table(False, True))
    jpt_sectors = (jpt_size + SECTOR - 1) // SECTOR
    jlpt_lba = lba; lba += jpt_sectors
    jmpt_lba = lba; lba += jpt_sectors

    catalog_lba = lba; lba += 1

    # directory extents: compute size (records may not straddle sectors)
    def dir_size(d, joliet=False):
        recs = [34, 34]
        for c in d.children:
            nm = c.jident() if joliet else c.ident().encode('ascii')
            l = 33 + len(nm)
            if l % 2: l += 1
            recs.append(l)
        size = 0
        used = 0
        for r in recs:
            if used + r > SECTOR:
                size += SECTOR
                used = 0
            used += r
        size += SECTOR
        return size

    for d in dirs:
        d.size = dir_size(d)
        d.lba = lba
        lba += d.size // SECTOR
    for d in dirs:
        d.jsize = dir_size(d, True)
        d.jlba = lba
        lba += d.jsize // SECTOR

    # files, boot image first
    files = []
    def collect(d):
        for c in d.children:
            if c.is_dir:
                collect(c)
            else:
                files.append(c)
    collect(root)
    noboot = boot_rel == '-'
    boot_abs = None if noboot else os.path.normpath(os.path.join(staging, boot_rel))
    files.sort(key=lambda f: (os.path.normpath(f.path) != boot_abs, f.path))
    for f in files:
        f.lba = lba
        lba += max(1, (f.size + SECTOR - 1) // SECTOR)

    total = lba
    img = bytearray(total * SECTOR)

    def put(sector, data):
        off = sector * SECTOR
        img[off:off + len(data)] = data

    # directories: the ISO 9660 tree, then the Joliet one (same files)
    for joliet in (False, True):
        for d in dirs:
            dl, ds = (d.jlba, d.jsize) if joliet else (d.lba, d.size)
            buf = bytearray(ds)
            recs = [dir_record(dl, ds, 2, b'\x00', now)]
            parent = d.parent if d.parent else d
            recs.append(dir_record(parent.jlba if joliet else parent.lba, parent.jsize if joliet else parent.size, 2, b'\x01', now))
            for c in sorted(d.children, key=lambda c: c.jident()) if joliet else d.children:
                cl, cs = (c.jlba, c.jsize) if (joliet and c.is_dir) else (c.lba, c.size)
                recs.append(dir_record(cl, cs, 2 if c.is_dir else 0,
                                       c.jident() if joliet else c.ident().encode('ascii'), now))
            pos = 0
            for r in recs:
                if (pos % SECTOR) + len(r) > SECTOR:
                    pos = (pos // SECTOR + 1) * SECTOR
                buf[pos:pos + len(r)] = r
                pos += len(r)
            put(dl, buf)

    put(lpt_lba, path_table(False))
    put(mpt_lba, path_table(True))
    put(jlpt_lba, path_table(False, True))
    put(jmpt_lba, path_table(True, True))
    joliet_info = (jpt_size, jlpt_lba, jmpt_lba, root, now)

    # file data
    boot_node = None
    by_rel = {}
    for f in files:
        with open(f.path, 'rb') as fh:
            data = bytearray(fh.read())
        rel = os.path.relpath(f.path, staging).replace(os.sep, '/')
        by_rel[rel.upper()] = f
        if os.path.normpath(f.path) == boot_abs:
            boot_node = (f, data)
        else:
            put(f.lba, data)

    put(svd_lba, joliet_svd(total, joliet_info))
    if noboot:
        # a data disc: no boot record; the joliet descriptor moves up, the terminator after it
        put(br_lba, joliet_svd(total, joliet_info))
        put(svd_lba, terminator())
        return finish_data_disc(img, total, pvd_lba, term_lba, lpt_lba, mpt_lba, pt_size, root, now, out_path)
    assert boot_node, "boot image not found in staging dir"
    bf, bdata = boot_node

    # patch the loader's boot file table
    sig = b'APXBOOTTABLE'
    at = bdata.find(sig)
    assert at >= 0, "APXLDR boot table signature not found"
    tbl = at + 24                       # 'APXBOOTTABLE', count, sector shift, reserved
    max_entries = struct.unpack_from('<I', bdata, at + 12)[0]
    struct.pack_into('<I', bdata, at + 16, 11)   # 2048-byte sectors on a CD
    struct.pack_into('<I', bdata, at + 20, total)  # the whole disc, for a start from a USB drive
    assert len(bootfiles) <= max_entries - (1 if mbr_path else 0), \
        "too many boot files (a USB start needs one free entry for the disc image)"
    for idx, rel in enumerate(bootfiles):
        f = by_rel[rel.upper()]
        entry = tbl + idx * 48
        name = ('\\' + rel.replace('/', '\\')).encode('ascii')
        assert len(name) < 40
        struct.pack_into('<II', bdata, entry, f.lba, f.size)
        bdata[entry + 8:entry + 48] = pad(name, 40, b'\x00')
    put(bf.lba, bdata)
    boot_sectors_512 = (len(bdata) + 511) // 512

    # El Torito boot catalog
    cat = bytearray(SECTOR)
    val = bytearray(32)
    val[0] = 1                          # header id
    val[1] = 0                          # platform x86
    val[4:28] = pad(b'APEXOS', 24, b'\x00')
    val[30] = 0x55; val[31] = 0xAA
    s = sum(struct.unpack('<16H', bytes(val))) & 0xFFFF
    struct.pack_into('<H', val, 28, (-s) & 0xFFFF)
    cat[0:32] = val
    ent = bytearray(32)
    ent[0] = 0x88                       # bootable
    ent[1] = 0                          # no emulation
    struct.pack_into('<H', ent, 2, 0)   # load segment (0 = 0x07C0)
    ent[4] = 0
    struct.pack_into('<H', ent, 6, boot_sectors_512)
    struct.pack_into('<I', ent, 8, bf.lba)
    cat[32:64] = ent
    efi = by_rel[efi_rel.upper()] if efi_rel else None
    if efi:
        sec = bytearray(32)
        sec[0] = 0x91                   # the last section header
        sec[1] = 0xEF                   # UEFI
        struct.pack_into('<H', sec, 2, 1)
        cat[64:96] = sec
        ent = bytearray(32)
        ent[0] = 0x88
        struct.pack_into('<H', ent, 6, min((efi.size + 511) // 512, 0xFFFF))
        struct.pack_into('<I', ent, 8, efi.lba)
        cat[96:128] = ent
    put(catalog_lba, cat)

    if mbr_path:
        with open(mbr_path, 'rb') as fh:
            mbr = bytearray(fh.read()[:440].ljust(440, b'\x00'))
        sig = mbr.find(b'APXHYB\x00\x00')
        assert sig >= 0, "hybrid MBR signature not found"
        dap = sig + 8
        struct.pack_into('<H', mbr, dap + 2, boot_sectors_512)
        struct.pack_into('<I', mbr, dap + 8, bf.lba * 4)
        # padded to whole megabytes on the USB drive, like isohybrid does
        img_bytes = (len(img) + 0xFFFFF) & ~0xFFFFF
        img.extend(b'\x00' * (img_bytes - len(img)))
        sectors = img_bytes // 512
        def chs(lba):
            c, h, s_ = lba // (64 * 32), (lba // 32) % 64, lba % 32 + 1
            if c > 1023: return bytes([0xFE, 0xFF, 0xFF])
            return bytes([h, ((c >> 2) & 0xC0) | s_, c & 0xFF])
        part = bytes([0x80]) + chs(0) + bytes([0x17]) + chs(sectors - 1) + struct.pack('<II', 0, sectors)
        part2 = b'\x00' * 16
        if efi:                         # UEFI firmware starts a USB drive from its EFI System Partition
            n = (efi.size + 511) // 512
            part2 = bytes([0]) + chs(efi.lba * 4) + bytes([0xEF]) + chs(efi.lba * 4 + n - 1) + struct.pack('<II', efi.lba * 4, n)
        sector0 = mbr + struct.pack('<I', (int(now) & 0xFFFFFFFF) ^ 0x41505853) + b'\x00\x00' + part + part2 + b'\x00' * 32 + b'\x55\xAA'
        assert len(sector0) == 512
        img[0:512] = sector0

    # Primary volume descriptor
    pvd = bytearray(SECTOR)
    pvd[0] = 1
    pvd[1:6] = b'CD001'
    pvd[6] = 1
    pvd[8:40] = pad(b'APEXOS', 32)
    pvd[40:72] = pad(os.environ.get('APEX_VOLID', 'APEXOS').encode(), 32)
    pvd[80:88] = both32(total)
    pvd[120:124] = both16(1)
    pvd[124:128] = both16(1)
    pvd[128:132] = both16(SECTOR)
    pvd[132:140] = both32(pt_size)
    struct.pack_into('<I', pvd, 140, lpt_lba)
    struct.pack_into('>I', pvd, 148, mpt_lba)
    rootrec = dir_record(root.lba, root.size, 2, b'\x00', now)
    pvd[156:156 + 34] = rootrec
    pvd[190:318] = pad(b'APEXOS', 128)
    pvd[318:446] = pad(b'APEX STUDIOS', 128)
    pvd[446:574] = pad(b'APEXOS BUILD TOOLS', 128)
    pvd[574:702] = pad(b'APEXOS BOOTABLE CD', 128)
    pvd[702:739] = pad(b'', 37)
    pvd[739:776] = pad(b'', 37)
    pvd[776:813] = pad(b'', 37)
    pvd[813:830] = dec_datetime(now)
    pvd[830:847] = dec_datetime(now)
    pvd[847:864] = b'0' * 16 + b'\x00'
    pvd[864:881] = dec_datetime(now)
    pvd[881] = 1
    put(pvd_lba, pvd)

    br = bytearray(SECTOR)
    br[0] = 0
    br[1:6] = b'CD001'
    br[6] = 1
    br[7:39] = pad(b'EL TORITO SPECIFICATION', 32, b'\x00')
    struct.pack_into('<I', br, 71, catalog_lba)
    put(br_lba, br)

    term = bytearray(SECTOR)
    term[0] = 255
    term[1:6] = b'CD001'
    term[6] = 1
    put(term_lba, term)

    with open(out_path, 'wb') as fh:
        fh.write(img)
    print(f"mkiso: wrote {out_path}: {total} sectors ({total * SECTOR / 1048576:.1f} MB), "
          f"boot image {boot_sectors_512} x 512 at LBA {bf.lba}, {len(bootfiles)} boot files")


def terminator():
    term = bytearray(SECTOR)
    term[0] = 255
    term[1:6] = b'CD001'
    term[6] = 1
    return term


def joliet_svd(total, info):
    """the Joliet supplementary volume descriptor (UCS-2 names, level 3)"""
    jpt_size, jlpt_lba, jmpt_lba, root, now = info
    svd = bytearray(SECTOR)
    svd[0] = 2
    svd[1:6] = b'CD001'
    svd[6] = 1
    def u(s, n): return pad(s.encode('utf-16-be'), n, b'\x00')
    svd[8:40] = u('APEXOS', 32)
    svd[40:72] = u(os.environ.get('APEX_VOLID', 'APEXOS'), 32)
    svd[80:88] = both32(total)
    svd[88:91] = b'%/E'
    svd[120:124] = both16(1)
    svd[124:128] = both16(1)
    svd[128:132] = both16(SECTOR)
    svd[132:140] = both32(jpt_size)
    struct.pack_into('<I', svd, 140, jlpt_lba)
    struct.pack_into('>I', svd, 148, jmpt_lba)
    svd[156:156 + 34] = dir_record(root.jlba, root.jsize, 2, b'\x00', now)
    svd[813:830] = dec_datetime(now)
    svd[830:847] = dec_datetime(now)
    svd[847:864] = b'0' * 16 + b'\x00'
    svd[864:881] = dec_datetime(now)
    svd[881] = 1
    return svd


def finish_data_disc(img, total, pvd_lba, term_lba, lpt_lba, mpt_lba, pt_size, root, now, out_path):
    """a plain data CD: the volume descriptor and the terminator, no boot record"""
    def put(sector, data):
        off = sector * SECTOR
        img[off:off + len(data)] = data
    pvd = bytearray(SECTOR)
    pvd[0] = 1
    pvd[1:6] = b'CD001'
    pvd[6] = 1
    pvd[8:40] = pad(b'APEXOS', 32)
    pvd[40:72] = pad(os.environ.get('APEX_VOLID', 'DATA').encode(), 32)
    pvd[80:88] = both32(total)
    pvd[120:124] = both16(1)
    pvd[124:128] = both16(1)
    pvd[128:132] = both16(SECTOR)
    pvd[132:140] = both32(pt_size)
    struct.pack_into('<I', pvd, 140, lpt_lba)
    struct.pack_into('>I', pvd, 148, mpt_lba)
    pvd[156:156 + 34] = dir_record(root.lba, root.size, 2, b'\x00', now)
    pvd[190:318] = pad(b'', 128)
    pvd[318:446] = pad(b'', 128)
    pvd[446:574] = pad(b'APEXOS BUILD TOOLS', 128)
    pvd[574:702] = pad(b'', 128)
    pvd[702:813] = pad(b'', 111)
    pvd[813:830] = dec_datetime(now)
    pvd[830:847] = dec_datetime(now)
    pvd[847:864] = b'0' * 16 + b'\x00'
    pvd[864:881] = dec_datetime(now)
    pvd[881] = 1
    put(pvd_lba, pvd)
    term = bytearray(SECTOR)
    term[0] = 255
    term[1:6] = b'CD001'
    term[6] = 1
    put(term_lba, term)
    with open(out_path, 'wb') as fh:
        fh.write(img)
    print(f"mkiso: wrote data disc {out_path}: {total} sectors ({total * SECTOR / 1048576:.1f} MB)")


if __name__ == '__main__':
    args = sys.argv[1:]
    bootfiles = []
    if '--bootfiles' in args:
        i = args.index('--bootfiles')
        bootfiles = [b for b in args[i + 1].split(',') if b]
        del args[i:i + 2]
    mbr = None
    if '--mbr' in args:
        i = args.index('--mbr')
        mbr = args[i + 1]
        del args[i:i + 2]
    efi = None
    if '--efi' in args:
        i = args.index('--efi')
        efi = args[i + 1]
        del args[i:i + 2]
    if len(args) != 3:
        print(__doc__)
        sys.exit(1)
    build(args[0], args[1], args[2], bootfiles, mbr, efi)
