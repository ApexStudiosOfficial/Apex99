"""mkzips.py RELEASE OUT - the release packed for sending: ApexOS-x86-64.zip and ApexOS-x86.zip (the editions,
with ProductKeys.txt; one zip would be over the 400 MB a file can be), ApexOS-Ultimate.zip (Ultimate for both
architectures: it carries the Office, Games and Live discs, so it's the biggest), ApexOSExtras.zip and ApexOffice.zip"""
import zipfile, glob, os, sys
rel, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
groups = {
    'ApexOS-x86-64.zip': sorted(f for f in glob.glob(rel + '/ApexOS-*-x86-64.iso') if 'Ultimate' not in f) + [rel + '/ProductKeys.txt'],
    'ApexOS-x86.zip': sorted(f for f in glob.glob(rel + '/ApexOS-*-x86.iso') if 'Ultimate' not in f) + [rel + '/ProductKeys.txt'],
    'ApexOS-Ultimate.zip': sorted(glob.glob(rel + '/ApexOS-Ultimate-*.iso')) + [rel + '/ProductKeys.txt'],
    'ApexOSExtras.zip': [rel + '/' + n for n in ('ApexGuestAdditions.iso', 'ApexLive.iso', 'ApexGames.iso', 'ApexPlus.iso')],
    'ApexOffice.zip': sorted(glob.glob(rel + '/ApexOffice-*.iso')),
}
for name, files in groups.items():
    p = os.path.join(out, name)
    with zipfile.ZipFile(p, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for f in files:
            if os.path.exists(f): z.write(f, os.path.basename(f))
    print('mkzips: %s (%d files, %d MB)' % (name, len(files), os.path.getsize(p) >> 20))
