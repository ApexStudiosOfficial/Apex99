#!/usr/bin/env python3
"""mkfat32.py OUT.IMG SIZE_MB SRCDIR [LABEL] - a hard disk image (MBR, one FAT32 partition) holding
SRCDIR's tree, the way px64 (kernel/px64, Milestone 39) keeps POSIX files on ApexOS's drives:
characters Windows names can't have (\\ : * ? " < > |, a trailing dot or space) become U+F000 plus
the character, and symbolic links become small System files holding "!<symlink>" and the target.
Used to give a test machine a disk with Wine and a Wine prefix on it (docs/STEAM.md)."""
import os, stat, struct, sys, time

SECTOR = 512
SPC = 8                      # 4 KB clusters
CLUSTER = SECTOR * SPC
PART_START = 2048
RESERVED = 32

def lfn_checksum(short):
    s = 0
    for c in short:
        s = (((s & 1) << 7) + (s >> 1) + c) & 0xFF
    return s

def escape(name):
    out = []
    for i, ch in enumerate(name):
        c = ord(ch)
        if c < 32 or ch in '\\:*?"<>|':
            c += 0xF000
        out.append(chr(c))
    if out and out[-1] in '. ' and name not in ('.', '..'):
        out[-1] = chr(0xF000 + ord(out[-1]))
    return ''.join(out)

def short_name(name, taken):
    base, _, ext = name.rpartition('.') if '.' in name.lstrip('.') else (name, '', '')
    clean = lambda t: ''.join(c for c in t.upper() if c.isascii() and (c.isalnum() or c in '$%\'-_@~`!(){}^#&'))
    b, e = clean(base)[:8] or 'X', clean(ext)[:3]
    if b == base and e == ext and len(base) <= 8 and len(ext) <= 3 and (b, e) not in taken:
        taken.add((b, e))
        return (b.ljust(8) + e.ljust(3)).encode(), False
    for n in range(1, 1000000):
        t = clean(base)[:max(1, 8 - len(str(n)) - 1)] + '~' + str(n)
        if (t, e) not in taken:
            taken.add((t, e))
            return (t.ljust(8) + e.ljust(3)).encode(), True
    raise SystemExit('too many similar names')

def fat_time(t):
    lt = time.localtime(max(t, 315532800))
    return ((lt.tm_hour << 11) | (lt.tm_min << 5) | (lt.tm_sec // 2),
            ((lt.tm_year - 1980) << 9) | (lt.tm_mon << 5) | lt.tm_mday)

class Image:
    def __init__(self, path, size_mb, label):
        self.f = open(path, 'wb+')
        self.total = size_mb * 1024 * 1024 // SECTOR
        self.f.truncate(self.total * SECTOR)
        psize = self.total - PART_START
        clusters = psize // SPC
        self.fat_sectors = (clusters * 4 + 8 + SECTOR - 1) // SECTOR
        self.data = PART_START + RESERVED + 2 * self.fat_sectors
        self.clusters = (self.total - self.data) // SPC
        if self.clusters < 65525: raise SystemExit('too small for FAT32')
        self.fat = [0] * (self.clusters + 2)
        self.fat[0], self.fat[1] = 0x0FFFFFF8, 0x0FFFFFFF
        self.next = 2
        self.psize, self.label = psize, label

    def alloc(self, nbytes):
        n = max(1, (nbytes + CLUSTER - 1) // CLUSTER)
        first = self.next
        if first + n > self.clusters + 2: raise SystemExit('the image is full')
        for i in range(n - 1): self.fat[first + i] = first + i + 1
        self.fat[first + n - 1] = 0x0FFFFFFF
        self.next += n
        return first

    def write_at(self, cluster, data):
        self.f.seek((self.data + (cluster - 2) * SPC) * SECTOR)
        self.f.write(data)

    def entries(self, name, short, lossy, attr, cluster, size, mtime):
        out = b''
        if lossy or name != short.decode().strip():
            u = name.encode('utf-16-le')
            chars = [u[i:i + 2] for i in range(0, len(u), 2)] + [b'\0\0']
            while len(chars) % 13: chars.append(b'\xff\xff')
            parts = [chars[i:i + 13] for i in range(0, len(chars), 13)]
            ck = lfn_checksum(short)
            for i in range(len(parts) - 1, -1, -1):
                p = parts[i]
                seq = (i + 1) | (0x40 if i == len(parts) - 1 else 0)
                out += bytes([seq]) + b''.join(p[0:5]) + bytes([0x0F, 0, ck]) + b''.join(p[5:11]) + b'\0\0' + b''.join(p[11:13])
        t, d = fat_time(mtime)
        out += struct.pack('<11sBBBHHHHHHHI', short, attr, 0, 0, t, d, d, cluster >> 16, t, d, cluster & 0xFFFF, size)
        return out

    def add_dir(self, src, cluster, parent, root=False):
        taken = set()
        recs = []
        dot = lambda n: (n.ljust(11)).encode()
        t, d = fat_time(time.time())
        if root:
            recs.append(struct.pack('<11sBBBHHHHHHHI', self.label.upper().ljust(11)[:11].encode(), 0x08, 0, 0, t, d, d, 0, t, d, 0, 0))
        else:
            recs.append(struct.pack('<11sBBBHHHHHHHI', dot('.'), 0x10, 0, 0, t, d, d, cluster >> 16, t, d, cluster & 0xFFFF, 0))
            recs.append(struct.pack('<11sBBBHHHHHHHI', dot('..'), 0x10, 0, 0, t, d, d, parent >> 16, t, d, parent & 0xFFFF, 0))
        kids = []
        for n in sorted(os.listdir(src)):
            p = os.path.join(src, n)
            st = os.lstat(p)
            name = escape(n)
            short, lossy = short_name(name, taken)
            if stat.S_ISLNK(st.st_mode):
                data = b'!<symlink>' + os.readlink(p).encode()
                c = self.alloc(len(data))
                self.write_at(c, data)
                recs.append(self.entries(name, short, lossy, 0x04 | 0x20, c, len(data), st.st_mtime))
            elif stat.S_ISDIR(st.st_mode):
                kids.append((p, name, short, lossy, st.st_mtime))
            else:
                size = st.st_size
                c = self.alloc(size) if size else 0
                if size:
                    with open(p, 'rb') as fh:
                        self.write_at(c, fh.read())
                recs.append(self.entries(name, short, lossy, 0x20, c, size, st.st_mtime))
        # folders: their clusters first (the entries need them), then what's in them
        sub = []
        for p, name, short, lossy, mt in kids:
            nents = sum(1 for _ in os.listdir(p)) + 2
            c = self.alloc(max(CLUSTER, nents * 32 * 6))
            recs.append(self.entries(name, short, lossy, 0x10, c, 0, mt))
            sub.append((p, c))
        blob = b''.join(recs)
        chain_len = 0
        c = cluster
        while True:
            chain_len += 1
            if self.fat[c] >= 0x0FFFFFF8: break
            c = self.fat[c]
        if len(blob) > chain_len * CLUSTER: raise SystemExit('folder too big: %s' % src)
        self.write_at(cluster, blob)
        for p, c in sub:
            self.add_dir(p, c, 0 if root else cluster)

    def finish(self):
        # MBR
        mbr = bytearray(512)
        mbr[446:462] = struct.pack('<B3sB3sII', 0x80, b'\xfe\xff\xff', 0x0C, b'\xfe\xff\xff', PART_START, self.psize)
        mbr[510:512] = b'\x55\xaa'
        self.f.seek(0)
        self.f.write(mbr)
        # boot sector, FSInfo, backup
        bs = bytearray(512)
        bs[0:3] = b'\xEB\x58\x90'
        bs[3:11] = b'APEXOS  '
        struct.pack_into('<HBHBHHBHHHII', bs, 11, SECTOR, SPC, RESERVED, 2, 0, 0, 0xF8, 0, 63, 255, PART_START, self.psize)
        struct.pack_into('<IHHIHH', bs, 36, self.fat_sectors, 0, 0, 2, 1, 6)
        bs[64] = 0x80
        bs[66] = 0x29
        struct.pack_into('<I', bs, 67, 0x41504558)
        bs[71:82] = self.label.upper().ljust(11)[:11].encode()
        bs[82:90] = b'FAT32   '
        bs[510:512] = b'\x55\xaa'
        free = self.clusters + 2 - self.next
        fsi = bytearray(512)
        struct.pack_into('<I', fsi, 0, 0x41615252)
        struct.pack_into('<III', fsi, 484, 0x61417272, free, self.next)
        fsi[510:512] = b'\x55\xaa'
        for base in (0, 6):
            self.f.seek((PART_START + base) * SECTOR); self.f.write(bs)
            self.f.seek((PART_START + base + 1) * SECTOR); self.f.write(fsi)
        fat = struct.pack('<%dI' % len(self.fat), *self.fat)
        for i in range(2):
            self.f.seek((PART_START + RESERVED + i * self.fat_sectors) * SECTOR)
            self.f.write(fat)
        self.f.close()

def main():
    out, size_mb, src = sys.argv[1], int(sys.argv[2]), sys.argv[3]
    label = sys.argv[4] if len(sys.argv) > 4 else 'DATA'
    img = Image(out, size_mb, label)
    root = img.alloc(CLUSTER * 4)
    img.add_dir(src, root, 0, True)
    used = img.next - 2
    img.finish()
    print('%s: %d MB, %d of %d clusters used' % (out, size_mb, used, img.clusters))

if __name__ == '__main__':
    main()
