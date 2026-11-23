#!/usr/bin/env python3
"""mkefiimg.py OUT.IMG SIZE_MB DEST=SRC ... - a FAT16 image for the disc's UEFI El Torito entry and
the EFI System Partition of a USB drive (Milestone 28). DEST is a path in the image
("EFI/BOOT/BOOTX64.EFI"); folders are made as needed, long names get VFAT entries."""
import struct, sys, time

SECTOR = 512

def lfn_checksum(short):
    s = 0
    for c in short:
        s = (((s & 1) << 7) + (s >> 1) + c) & 0xFF
    return s

def short_name(name, taken):
    base, _, ext = name.rpartition('.') if '.' in name else (name, '', '')
    clean = lambda t: ''.join(c for c in t.upper() if c.isalnum() or c in '$%\'-_@~`!(){}^#&')
    b, e = clean(base), clean(ext)[:3]
    exact = (b == base and e == ext and len(b) <= 8 and len(ext) <= 3)
    if exact and (b, e) not in taken:
        taken.add((b, e))
        return (b.ljust(8) + e.ljust(3)).encode(), False
    for n in range(1, 100):
        t = b[:8 - len(str(n)) - 1] + '~' + str(n)
        if (t, e) not in taken:
            taken.add((t, e))
            return (t.ljust(8) + e.ljust(3)).encode(), True
    raise SystemExit('too many similar names')

def fat_time(t):
    lt = time.localtime(t)
    return ((lt.tm_hour << 11) | (lt.tm_min << 5) | (lt.tm_sec // 2),
            ((lt.tm_year - 1980) << 9) | (lt.tm_mon << 5) | lt.tm_mday)

def main():
    out, size_mb, specs = sys.argv[1], int(sys.argv[2]), sys.argv[3:]
    total = size_mb * 1024 * 1024 // SECTOR
    spc, reserved, nfats, root_entries = 1, 4, 2, 512
    clusters = total // spc
    fat_sectors = (clusters * 2 + 4 + SECTOR - 1) // SECTOR
    root_sectors = root_entries * 32 // SECTOR
    data_start = reserved + nfats * fat_sectors + root_sectors
    nclusters = (total - data_start) // spc
    assert 4085 <= nclusters < 65525, 'not a FAT16 size'
    img = bytearray(total * SECTOR)
    fat = [0xFFF8, 0xFFFF] + [0] * (nclusters + 2)
    next_free = [2]
    now = time.time()
    tm, dt = fat_time(now)

    def alloc(nbytes):
        n = max(1, (nbytes + spc * SECTOR - 1) // (spc * SECTOR))
        first = next_free[0]
        for k in range(n):
            fat[first + k] = first + k + 1 if k + 1 < n else 0xFFFF
        next_free[0] += n
        assert next_free[0] < nclusters + 2, 'the image is too small'
        return first, n

    def cluster_off(c): return (data_start + (c - 2) * spc) * SECTOR

    # the tree: dirs[path] = list of (name, is_dir, data or children)
    tree = {'': []}
    for spec in specs:
        dest, src = spec.split('=', 1)
        parts = dest.replace('\\', '/').split('/')
        for i in range(1, len(parts)):
            d = '/'.join(parts[:i])
            if d not in tree:
                tree[d] = []
                tree['/'.join(parts[:i - 1])].append((parts[i - 1], True, d))
        tree['/'.join(parts[:-1])].append((parts[-1], False, open(src, 'rb').read()))

    def entries_for(items, self_cluster, parent_cluster, is_root):
        out = bytearray()
        taken = set()
        if not is_root:
            out += b'.          ' + bytes([0x10]) + bytes(10) + struct.pack('<HHHI', tm, dt, self_cluster, 0)
            out += b'..         ' + bytes([0x10]) + bytes(10) + struct.pack('<HHHI', tm, dt, parent_cluster, 0)
        for name, is_dir, payload, first, size in items:
            sn, need_lfn = short_name(name, taken)
            if need_lfn or sn.decode().strip() != name.upper():
                chk = lfn_checksum(sn)
                u = name.encode('utf-16-le') + b'\x00\x00'
                chunks = [u[i:i + 26] for i in range(0, len(u), 26)]
                for idx in range(len(chunks) - 1, -1, -1):
                    c = chunks[idx].ljust(26, b'\xff')
                    seq = idx + 1 | (0x40 if idx == len(chunks) - 1 else 0)
                    out += bytes([seq]) + c[0:10] + bytes([0x0F, 0, chk]) + c[10:22] + b'\x00\x00' + c[22:26]
            attr = 0x10 if is_dir else 0x20
            out += sn + bytes([attr, 0, 0]) + struct.pack('<HHHHHHHI', tm, dt, dt, 0, tm, dt, first, 0 if is_dir else size)
        return out

    def write_dir(path, self_cluster, parent_cluster):
        items = []
        for name, is_dir, payload in tree[path]:
            if is_dir:
                first, _ = alloc(spc * SECTOR * 2)
                items.append((name, True, payload, first, 0))
            else:
                first, n = alloc(len(payload))
                o = cluster_off(first)
                img[o:o + len(payload)] = payload
                items.append((name, False, payload, first, len(payload)))
        data = entries_for(items, self_cluster, parent_cluster, path == '')
        if path == '':
            assert len(data) <= root_entries * 32
            o = (reserved + nfats * fat_sectors) * SECTOR
        else:
            assert len(data) <= spc * SECTOR * 2
            o = cluster_off(self_cluster)
        img[o:o + len(data)] = data
        for name, is_dir, payload, first, size in items:
            if is_dir:
                write_dir(payload, first, 0 if path == '' else self_cluster)

    write_dir('', 0, 0)
    bs = bytearray(SECTOR)
    bs[0:3] = b'\xEB\x3C\x90'
    bs[3:11] = b'APEXOS  '
    struct.pack_into('<HBHBHHBHHHII', bs, 11, SECTOR, spc, reserved, nfats, root_entries,
                     total if total < 65536 else 0, 0xF8, fat_sectors, 32, 64, 0, total if total >= 65536 else 0)
    struct.pack_into('<BBBI', bs, 36, 0x80, 0, 0x29, int(now) & 0xFFFFFFFF)
    bs[43:54] = b'APEXOS EFI '
    bs[54:62] = b'FAT16   '
    bs[510:512] = b'\x55\xAA'
    img[0:SECTOR] = bs
    fatb = b''.join(struct.pack('<H', v) for v in fat[:nclusters + 2])
    for k in range(nfats):
        o = (reserved + k * fat_sectors) * SECTOR
        img[o:o + len(fatb)] = fatb
    open(out, 'wb').write(img)
    print(f'mkefiimg: wrote {out}: {size_mb} MB FAT16, {len(specs)} files')

if __name__ == '__main__':
    main()
