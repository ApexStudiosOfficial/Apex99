"""ntfscheck.py IMG - an independent consistency check of an NTFS image: records, attributes, runs vs $Bitmap,
$MFT bitmap vs records in use, every folder index (order, B-tree shape, keys vs the files' FILE_NAMEs, link counts)."""
import struct, sys
img = open(sys.argv[1], 'rb').read()
errs = []
def err(m):
    errs.append(m)
    if len(errs) < 60: print('ERROR', m)
bs = img[:512]
bps = struct.unpack_from('<H', bs, 11)[0]; spc = bs[13]
cs = bps * spc
total = struct.unpack_from('<Q', bs, 40)[0] // spc
mftlcn = struct.unpack_from('<Q', bs, 48)[0]
cpr = struct.unpack_from('<b', bs, 64)[0]; rs = cpr * cs if cpr > 0 else 1 << -cpr
cpi = struct.unpack_from('<b', bs, 68)[0]; ibs = cpi * cs if cpi > 0 else 1 << -cpi
def unfix(b, size):
    b = bytearray(b)
    off, cnt = struct.unpack_from('<HH', b, 4)
    usn = b[off:off+2]
    for i in range(1, cnt):
        if b[i*512-2:i*512] != usn: return None
        b[i*512-2:i*512] = b[off+2*i:off+2*i+2]
    return bytes(b)
def runs(a):
    o = struct.unpack_from('<H', a, 32)[0]; vcn = struct.unpack_from('<q', a, 16)[0]; lcn = 0; out = []
    while o < len(a) and a[o]:
        lb, ob = a[o] & 15, a[o] >> 4; o += 1
        ln = int.from_bytes(a[o:o+lb], 'little'); o += lb
        if ob:
            d = int.from_bytes(a[o:o+ob], 'little', signed=True); o += ob; lcn += d; out.append((vcn, lcn, ln))
        else: out.append((vcn, None, ln))
        vcn += ln
    return out
def attrs(r):
    o = struct.unpack_from('<H', r, 20)[0]
    used = struct.unpack_from('<I', r, 24)[0]
    while True:
        t, ln = struct.unpack_from('<II', r, o)
        if t == 0xFFFFFFFF:
            if o + 8 != used and o + 4 > used: err('bytes-used mismatch')
            break
        if ln < 16 or o + ln > len(r): err('bad attribute length'); break
        a = r[o:o+ln]
        nl, noff = a[9], struct.unpack_from('<H', a, 10)[0]
        name = a[noff:noff+nl*2].decode('utf-16le')
        yield t, name, a
        o += ln
    if used > len(r): err('bytes used > record')
def stream(rl, size):
    out = bytearray()
    for vcn, lcn, ln in rl:
        out += img[lcn*cs:(lcn+ln)*cs] if lcn is not None else bytes(ln*cs)
    return bytes(out[:size])
r0 = unfix(img[mftlcn*cs:mftlcn*cs+rs], rs)
mftruns = mftsize = None
for t, n, a in attrs(r0):
    if t == 0x80 and n == '': mftruns = runs(a); mftsize = struct.unpack_from('<Q', a, 48)[0]
    if t == 0xB0:
        mftbm = stream(runs(a), struct.unpack_from('<Q', a, 48)[0]) if a[8] else a[struct.unpack_from('<H', a, 20)[0]:][:struct.unpack_from('<I', a, 16)[0]]
mft = stream(mftruns, mftsize)
nrec = mftsize // rs
used = bytearray((total + 7) // 8)
def mark(lcn, ln, who):
    for c in range(lcn, lcn + ln):
        if c >= total: err('%s: cluster %d past the end' % (who, c)); return
        if used[c >> 3] >> (c & 7) & 1: err('%s: cluster %d used twice' % (who, c)); return
        used[c >> 3] |= 1 << (c & 7)
recs = {}
for n in range(nrec):
    raw = mft[n*rs:(n+1)*rs]
    if raw[:4] != b'FILE': continue
    r = unfix(raw, rs)
    if r is None: err('record %d: bad fixup' % n); continue
    flags = struct.unpack_from('<H', r, 22)[0]
    inuse = flags & 1
    bit = mftbm[n >> 3] >> (n & 7) & 1 if n >> 3 < len(mftbm) else 0
    if inuse != bit and n >= 16: err('record %d: in use %d, bitmap %d' % (n, inuse, bit))
    if not inuse: continue
    recs[n] = r
    for t, name, a in attrs(r):
        if a[8]:
            rl = runs(a)
            alloc = struct.unpack_from('<Q', a, 40)[0]; size = struct.unpack_from('<Q', a, 48)[0]; init = struct.unpack_from('<Q', a, 56)[0]
            ncl = sum(x[2] for x in rl)
            if struct.unpack_from('<q', a, 16)[0] == 0 and ncl * cs != alloc and n != 8: err('record %d attr %x: alloc %d vs runs %d' % (n, t, alloc, ncl*cs))
            if not (init <= size <= alloc) and n != 8: err('record %d attr %x: sizes %d %d %d' % (n, t, init, size, alloc))
            last = struct.unpack_from('<q', a, 24)[0]
            if rl and rl[-1][0] + rl[-1][2] - 1 != last: err('record %d attr %x: last vcn' % (n, t))
            for vcn, lcn, ln in rl:
                if lcn is not None and n != 8: mark(lcn, ln, 'record %d attr %x' % (n, t))
        else:
            vl, vo = struct.unpack_from('<IH', a, 16)
            if vo + vl > len(a): err('record %d: resident value past attribute' % n)
# $BadClus (8) marks are separate; compare with $Bitmap
bmrec = recs[6]
for t, name, a in attrs(bmrec):
    if t == 0x80 and name == '': bitmap = stream(runs(a), struct.unpack_from('<Q', a, 48)[0])
diff = 0
for c in range(total):
    a = used[c >> 3] >> (c & 7) & 1; b = bitmap[c >> 3] >> (c & 7) & 1
    if a != b:
        diff += 1
        if diff < 10: err('cluster %d: used %d, $Bitmap %d' % (c, a, b))
if diff: err('%d clusters differ from $Bitmap' % diff)
# upcase
up = None
for t, name, a in attrs(recs[10]):
    if t == 0x80 and name == '': u = stream(runs(a), 131072); up = struct.unpack('<65536H', u)
def key(s): return [up[ord(c)] if ord(c) < 65536 else ord(c) for c in s]
def cmpname(a, b):
    ka, kb = key(a), key(b)
    for x, y in zip(ka, kb):
        if x != y: return -1 if x < y else 1
    return (len(a) > len(b)) - (len(a) < len(b))
import functools
names = {}   # record -> list of (parent, name, ns) from FILE_NAME attrs
for n, r in recs.items():
    for t, name, a in attrs(r):
        if t == 0x30:
            v = a[struct.unpack_from('<H', a, 20)[0]:]
            nl = v[64]; ns = v[65]
            names.setdefault(n, []).append((struct.unpack_from('<Q', v, 0)[0] & 0xFFFFFFFFFFFF, v[66:66+nl*2].decode('utf-16le'), ns))
seen = {}
def walk_index(n, r):
    root = alloc = None; bm = b''
    for t, name, a in attrs(r):
        if name == '$I30':
            if t == 0x90: root = a[struct.unpack_from('<H', a, 20)[0]:][:struct.unpack_from('<I', a, 16)[0]]
            if t == 0xA0: alloc = (runs(a), struct.unpack_from('<Q', a, 48)[0])
            if t == 0xB0: bm = a[struct.unpack_from('<H', a, 20)[0]:][:struct.unpack_from('<I', a, 16)[0]] if not a[8] else stream(runs(a), struct.unpack_from('<Q', a, 48)[0])
    if root is None: return
    bsize = struct.unpack_from('<I', root, 8)[0]
    unit = cs if bsize >= cs else 512
    data = stream(alloc[0], alloc[1]) if alloc else b''
    keys = []; visited = set(); depths = set()
    def node(hdr, base, depth, lo, hi):
        eo, tot, al, fl = struct.unpack_from('<IIII', base, hdr)
        p = hdr + eo
        if tot > al: err('dir %d: node total %d > allocated %d' % (n, tot, al))
        while True:
            ref, ln, kl, f = struct.unpack_from('<QHHH', base, p)
            if ln < 16 or p + ln > hdr + tot: err('dir %d: bad entry' % n); return
            if f & 1:
                if not fl & 1: err('dir %d: subnode in a leaf node' % n)
                vcn = struct.unpack_from('<q', base, p + ln - 8)[0]
                if vcn in visited: err('dir %d: block %d twice' % (n, vcn)); return
                visited.add(vcn)
                off = vcn * unit
                if off + bsize > len(data): err('dir %d: block %d past allocation' % (n, vcn)); return
                if not (bm[(off // bsize) >> 3] >> ((off // bsize) & 7) & 1): err('dir %d: block %d not in bitmap' % (n, vcn))
                blk = unfix(data[off:off+bsize], bsize)
                if not blk or blk[:4] != b'INDX': err('dir %d: block %d bad' % (n, vcn)); return
                if struct.unpack_from('<q', blk, 16)[0] != vcn: err('dir %d: block %d says vcn %d' % (n, vcn, struct.unpack_from('<q', blk, 16)[0]))
                node(24, blk, depth + 1, lo, None)
            elif fl & 1: err('dir %d: inner node entry without subnode' % n)
            if f & 2:
                if not f & 1: depths.add(depth)
                return
            k = base[p+16:p+16+kl]
            nm = k[66:66+k[64]*2].decode('utf-16le')
            keys.append((nm, ref & 0xFFFFFFFFFFFF, k[65], struct.unpack_from('<Q', k, 0)[0] & 0xFFFFFFFFFFFF))
            if not f & 1 and not fl & 1: depths.add(depth)
            p += ln
    node(16, root, 0, None, None)
    if len(depths) > 1: err('dir %d: leaves at different depths %s' % (n, depths))
    for i in range(1, len(keys)):
        if cmpname(keys[i-1][0], keys[i][0]) > 0: err('dir %d: out of order %r > %r' % (n, keys[i-1][0], keys[i][0]))
    for nm, ref, ns, parent in keys:
        if parent != n: err('dir %d: key %r says parent %d' % (n, nm, parent))
        if ref not in recs: err('dir %d: %r points at record %d not in use' % (n, nm, ref)); continue
        if (n, nm, ns) not in [(p, x, s) for p, x, s in names.get(ref, [])]: err('dir %d: %r (ns %d) not a FILE_NAME of record %d %s' % (n, nm, ns, ref, names.get(ref)))
        seen.setdefault(ref, []).append((n, nm, ns))
    # blocks in the bitmap but not reached
    nb = len(data) // bsize if bsize else 0
    for b in range(nb):
        if bm and (bm[b >> 3] >> (b & 7) & 1) and (b * bsize // unit) not in visited: err('dir %d: block %d in bitmap, unreachable' % (n, b))
for n, r in recs.items():
    if struct.unpack_from('<H', r, 22)[0] & 2: walk_index(n, r)
for n in recs:
    if struct.unpack_from('<Q', recs[n], 32)[0]: continue    # extension record
    fns = names.get(n, [])
    if n >= 16 and not fns: err('record %d: in use without a name' % n)
    for p, nm, ns in fns:
        if n == 5 and p == 5: continue
        if (p, nm, ns) not in seen.get(n, []) and n >= 16: err('record %d: name %r in %d is in no index' % (n, nm, p))
    links = struct.unpack_from('<H', recs[n], 18)[0]
    nondos = len([1 for x in fns if x[2] != 2])
    if n >= 16 and links != nondos: err('record %d: link count %d, names %d' % (n, links, nondos))
print('%d records in use, %d errors' % (len(recs), len(errs)))
sys.exit(1 if errs else 0)
