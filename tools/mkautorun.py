#!/usr/bin/env python3
"""mkautorun.py DISC LABEL - AUTORUN.INF for a program disc (Milestone 38).

ApexOS's AutoPlay (apexwin/autoplay.c) offers to run [autorun] open= when the disc goes in, and
double-clicking the drive runs it. A one-architecture disc (make ARCH=...) has SETUP.EXE; the
release's dual discs (tools/mkdual.py) have Setup-x86.exe and Setup-x86-64.exe, so 64-bit ApexOS
takes [autorun.amd64] (the section Windows x64 reads) and 32-bit ApexOS [autorun]."""
import os, sys
disc, label = sys.argv[1], sys.argv[2]
names = {n.lower(): n for n in os.listdir(disc)}
lines = ['[autorun]']
if 'setup-x86.exe' in names:
    lines += ['open=' + names['setup-x86.exe'], 'label=' + label]
    if 'setup-x86-64.exe' in names:
        lines += ['', '[autorun.amd64]', 'open=' + names['setup-x86-64.exe']]
else:
    lines += ['open=SETUP.EXE', 'label=' + label]
if 'setup.aim' in names: lines.insert(2, 'icon=' + names['setup.aim'])
open(os.path.join(disc, 'AUTORUN.INF'), 'w', newline='').write('\r\n'.join(lines) + '\r\n')
