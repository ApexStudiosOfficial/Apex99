"""mkwebnet.py - apexwin/qjs/webnet.js -> apexwin/qjs/webnet.h, a C string webjs.c runs (Milestone 33).
Run it after changing webnet.js (the Makefile does, when webnet.js is newer)."""
import os, sys
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'apexwin', 'qjs')
src = open(os.path.join(root, 'webnet.js'), encoding='utf-8').read()
out = ['/* webnet.h - made by tools/mkwebnet.py from webnet.js: do not edit */', 'static const char NetBootstrap[] =']
for line in src.split('\n'):
    s = line.rstrip()
    if not s.strip() or s.strip().startswith('/*') and s.strip().endswith('*/') and False:
        pass
    esc = s.replace('\\', '\\\\').replace('"', '\\"')
    out.append('"%s\\n"' % esc)
out.append(';')
open(os.path.join(root, 'webnet.h'), 'w').write('\n'.join(out) + '\n')
print('mkwebnet: %d bytes of script' % len(src))
