#!/usr/bin/env python3
"""
mkdual.py - one program disc for both kinds of ApexOS (Milestone 20).

usage: mkdual.py <x86 disc folder> <x86-64 disc folder> <out folder>

Each build (make ARCH=x86, make ARCH=x86-64) makes its own disc folder: SETUP.EXE and the
programs it installs (in GA / GA64, OFFICE / OFFICE64; the games are 32-bit POSIX programs,
the same for both). The dual disc has both: Setup-x86.exe and Setup-x86-64.exe, each with its
own folder, and the folders they share once. The README says which Setup is which.
"""
import os, shutil, sys

x86, x64, out = sys.argv[1:4]
shutil.rmtree(out, ignore_errors=True)
shutil.copytree(x86, out)
os.rename(os.path.join(out, 'SETUP.EXE'), os.path.join(out, 'Setup-x86.exe'))
shutil.copy(os.path.join(x64, 'SETUP.EXE'), os.path.join(out, 'Setup-x86-64.exe'))
for name in os.listdir(x64):
    src = os.path.join(x64, name)
    if os.path.isdir(src) and not os.path.exists(os.path.join(out, name)):
        shutil.copytree(src, os.path.join(out, name))          # the 64-bit programs' own folder

readme = os.path.join(out, 'README.TXT')
text = open(readme, newline='').read()
text = text.replace('double-click SETUP.EXE', 'double-click the Setup for your ApexOS')
text = text.replace('D:\\SETUP.EXE ', 'D:\\Setup-x86.exe ')
text += ('\r\nWhich Setup?\r\n'
         '  Setup-x86.exe     for 32-bit ApexOS (the x86 discs)\r\n'
         '  Setup-x86-64.exe  for 64-bit ApexOS (the x86-64 discs)\r\n'
         'Control Panel > System, or "ver" in the Command Prompt, says which one you have.\r\n')
open(readme, 'w', newline='').write(text)
