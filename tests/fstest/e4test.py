#!/usr/bin/env python3
"""ext4 read test: build trees, mke2fs -d them in several layouts, read every file back through
ApexOS's ext4 driver (t_ext4 get) and compare."""
import os, random, shutil, subprocess, sys
R = random.Random(38)
base = 'os.environ.get('E4T', '/tmp/e4t')'
src = base + '/src'
def mk():
    shutil.rmtree(src, ignore_errors=True); os.makedirs(src)
    files = {}
    def put(p, n):
        d = bytes(R.getrandbits(8) for _ in range(min(n, 4096))) * (n // 4096 + 1)
        d = d[:n]
        os.makedirs(os.path.dirname(src + '/' + p), exist_ok=True)
        open(src + '/' + p, 'wb').write(d); files[p] = d
    for i in range(40): put('small/f%03d.bin' % i, R.choice([0, 1, 59, 60, 511, 512, 1023, 4095, 4096, 4097, 9000]))
    for i in range(3000): put('big dir/entry number %04d with a long name.txt' % i, R.randint(0, 300))
    p = 'deep'
    for i in range(20): p += '/level%02d' % i
    put(p + '/bottom.txt', 1234)
    put('large/eight-mb.bin', 8 << 20)
    put('large/odd.bin', (3 << 20) + 777)
    # a sparse file with a hole in the middle
    with open(src + '/large/sparse.bin', 'wb') as f:
        f.write(b'A' * 5000); f.seek(6 << 20); f.write(b'B' * 3000)
    files['large/sparse.bin'] = b'A' * 5000 + bytes((6 << 20) - 5000) + b'B' * 3000
    os.symlink('small/f001.bin', src + '/link')
    put('Ünïcödé näme ✓.txt', 77)
    return files
layouts = {k: v for k, v in {
    'ext4-4k': ['-t', 'ext4', '-b', '4096'],
    'ext4-1k': ['-t', 'ext4', '-b', '1024'],
    'ext4-64bit-csum': ['-t', 'ext4', '-O', '64bit,metadata_csum', '-b', '4096'],
    'ext4-noflex': ['-t', 'ext4', '-O', '^flex_bg', '-b', '2048'],
    'ext4-inline': ['-t', 'ext4', '-O', 'inline_data'],
    'ext3': ['-t', 'ext3', '-b', '4096'],
    'ext2-1k': ['-t', 'ext2', '-b', '1024'],
    'ext4-bigalloc': ['-t', 'ext4', '-O', 'bigalloc', '-C', '16384'],
}.items() if len(sys.argv) < 2 or k in sys.argv[1:]}
files = mk()
total_bad = 0
for name, opts in layouts.items():
    img = base + '/' + name + '.img'
    if os.path.exists(img): os.remove(img)
    r = subprocess.run(['mke2fs', '-q', '-F', '-d', src] + opts + [img, '64M'], capture_output=True, text=True)
    if r.returncode: print(name, 'mke2fs failed', r.stderr.strip()); continue
    bad = 0
    out = base + '/out.bin'
    items = list(files.items())
    for p, d in items:
        if os.path.exists(out): os.remove(out)
        r = subprocess.run([os.path.join(os.path.dirname(os.path.abspath(__file__)), 't_ext4'), img, 'get', '\\' + p.replace('/', '\\'), out], capture_output=True, text=True)
        got = open(out, 'rb').read() if os.path.exists(out) else None
        if got != d:
            bad += 1
            if bad <= 3: print('  ', name, 'MISMATCH', p, len(d), None if got is None else len(got), r.stdout.strip().splitlines()[-1:] )
    # the listing of the big folder
    r = subprocess.run([os.path.join(os.path.dirname(os.path.abspath(__file__)), 't_ext4'), img, 'ls', '\\big dir'], capture_output=True, text=True)
    n = r.stdout.count('-> entry number')
    if n != 3000: bad += 1; print('  ', name, 'big dir lists', n)
    print('%-18s %d files, %d bad' % (name, len(items), bad), flush=True)
    total_bad += bad
print('TOTAL BAD', total_bad)
