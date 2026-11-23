import subprocess, sys, re
img = sys.argv[1]; out = open(sys.argv[2]).read().splitlines(); bad = 0; n = 0
for l in out:
    m = re.match(r'ok (.*) (\d+)$', l)
    if not m: continue
    p, size = m.group(1).replace('\\', '/'), int(m.group(2))
    i = int(re.search(r'(\d{4})', p).group(1))
    d = subprocess.run(['/home/claude/tools/inst/bin/ntfscat', img, p], capture_output=True).stdout
    exp = bytes(((((o) * 7 + i * 13) ^ (o >> 9)) & 0xFF) for o in range(size))
    n += 1
    if d != exp: bad += 1; print('MISMATCH', p, len(d), size)
print(n, 'files checked,', bad, 'bad')
