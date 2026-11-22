"""chkbootarea.py ISODIR - do the boot files fit in front of the first partition? (Milestone 38)

Setup packs the kernel and the boot-time fonts and pictures (apexwin/setup.c, modules[]) into the
sectors between sector 64 and the first partition: 4 MB on disks Setup partitioned before Milestone
38 (the first partition at sector 8192). Upgrades onto those disks need them to fit there, so the
build stops when they don't."""
import sys, os, shutil, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkassets
MODULES = ['SYSTEM32/APEXKRNL.EXE', 'FONTS/APXUI.FNT', 'FONTS/APXUIB.FNT', 'FONTS/APXDISP.FNT', 'FONTS/APXSMALL.FNT',
           'FONTS/APXMONO.FNT', 'CURSORS/ARROW.AIM', 'SYSTEM32/ORB.AIM', 'SYSTEM32/ORBHOT.AIM', 'SYSTEM32/ORBBIG.AIM',
           'SYSTEM32/LOGO.AIM', 'SYSTEM32/LOGOBLK.AIM']
LIMIT = 8192 - 16            # the old first partition, less room for the boot style sector
lba = 64
tmp = tempfile.mkdtemp()
try:
    for m in MODULES:
        src = os.path.join(sys.argv[1], 'APEX', m)
        t = os.path.join(tmp, os.path.basename(m)); shutil.copy(src, t)
        raw = os.path.getsize(t)
        mkassets.compress_file(t)
        size = min(os.path.getsize(t), raw)
        lba += ((size + 511) // 512 + 7) & ~7
finally:
    shutil.rmtree(tmp)
print('boot area: sectors 64-%d of %d (%d KB to spare)' % (lba, LIMIT, (LIMIT - lba) // 2))
if lba > LIMIT:
    sys.exit('chkbootarea: the boot files no longer fit in front of a 4 MB first partition - Setup would fail')
