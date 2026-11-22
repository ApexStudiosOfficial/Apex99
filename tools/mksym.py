#!/usr/bin/env python3
"""mksym.py NM_OUTPUT APEXKRNL.EXE OUT.SYM - the kernel's function names for crash reports (Milestone 35).

Format (little-endian):
  'APXSYM1\\0', u32 kernel TimeDateStamp, u32 count, u32 string bytes, u32 reserved,
  count x { u32 offset from the image base, u32 name offset }, then the NUL-terminated names.
The kernel loads it at start-up and only trusts it when the stamp matches its own header.
"""
import struct, sys

nm, exe, out = sys.argv[1:4]
d = open(exe, 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]
stamp = struct.unpack_from('<I', d, pe + 8)[0]
magic = struct.unpack_from('<H', d, pe + 24)[0]
base = struct.unpack_from('<Q', d, pe + 24 + 24)[0] if magic == 0x20b else struct.unpack_from('<I', d, pe + 24 + 28)[0]

syms = {}
data_start = None
for line in open(nm):
    p = line.split()
    if len(p) != 3: continue
    a, t, n = int(p[0], 16), p[1], p[2]
    if n == '__data_start__': data_start = a
    if t not in 'Tt' or a < base + 0x1000: continue
    if n.startswith('__rt_') or n.startswith('.') or n.startswith('__end') or n.startswith('__start'): continue
    if a not in syms or (syms[a].startswith('_') and not n.startswith('_')): syms[a] = n
items = sorted((a - base, n[:63]) for a, n in syms.items() if data_start is None or a < data_start)
names = bytearray()
table = bytearray()
for off, n in items:
    table += struct.pack('<II', off, len(names))
    names += n.encode() + b'\0'
open(out, 'wb').write(b'APXSYM1\0' + struct.pack('<IIII', stamp, len(items), len(names), 0) + table + names)
print('%s: %u functions, %u KB' % (out, len(items), (24 + len(table) + len(names)) // 1024))
