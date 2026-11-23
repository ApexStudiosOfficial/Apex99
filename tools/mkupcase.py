#!/usr/bin/env python3
"""mkupcase.py OUT.h - the up-case table that ApexOS's exFAT and NTFS formatters write (Milestone 38):
every UTF-16 code unit's simple upper-case letter, from Python's Unicode data, as runs
(first, count, step, delta): first, first+step, ... (count of them) each go up by delta."""
import sys

def table():
    t = list(range(0x10000))
    for c in range(0x10000):
        if 0xD800 <= c < 0xE000: continue
        u = chr(c).upper()
        if len(u) == 1 and ord(u) < 0x10000 and ord(u) != c and not (0xD800 <= ord(u) < 0xE000):
            t[c] = ord(u)
    return t

t = table()
# a simple greedy that never skips: walk the changed code points in order
rs, changed = [], [c for c in range(0x10000) if t[c] != c]
left = set(changed)
for a in changed:
    if a not in left: continue
    d = t[a] - a
    best = (1, 1)
    for step in (1, 2):
        n = 1
        while (a + n * step) in left and t[a + n * step] - (a + n * step) == d: n += 1
        if n > best[0]: best = (n, step)
    n, step = best
    for k in range(n): left.discard(a + k * step)
    rs.append((a, n, step, d & 0xFFFF))
# check
chk = list(range(0x10000))
for a, n, step, d in rs:
    for k in range(n): chk[a + k * step] = (a + k * step + d) & 0xFFFF
assert chk == t
with open(sys.argv[1], 'w') as f:
    f.write('/* made by tools/mkupcase.py: the simple upper case of every UTF-16 code unit, as runs */\n')
    f.write('typedef struct { USHORT First, Count; UCHAR Step; USHORT Delta; } UPCASE_RUN;\n')
    f.write('static const UPCASE_RUN UpcaseRuns[%d] = {\n' % len(rs))
    for k in range(0, len(rs), 6):
        f.write('    ' + ' '.join('{ 0x%04X, %d, %d, 0x%04X },' % r for r in rs[k:k + 6]) + '\n')
    f.write('};\n')
print('mkupcase: %d runs, %d code units changed' % (len(rs), len(changed)))
