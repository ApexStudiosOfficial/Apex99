#!/usr/bin/env python3
"""runtests.py - ApexOS's automated test run (Milestone 27)

    make test                     (both architectures, after building the Full discs)
    tools/runtests.py [--only NAME] [--keep] DISC...

Boots each Full disc in QEMU, headless, in several machines (BIOS and UEFI firmware, one and
two processors), and for each one:

  1. waits for the desktop, watching the debug log on COM1, and fails on a stop screen
  2. chooses "Try ApexOS", opens the Command Prompt and types SELFTEST
  3. reads the kernel's SELFTEST: lines back from the log

then prints a table and exits non-zero if anything failed.

Environment:
  QEMU        the qemu-system-x86_64 to use (default: from PATH)
  QEMU_BIOS   a folder for QEMU's -L (its firmware files), if it needs one
  OVMF64      OVMF code for the UEFI runs (x86-64 firmware); without it they're skipped
  OVMF32      the same for 32-bit UEFI firmware
"""
import json, os, re, shutil, socket, subprocess, sys, tempfile, time

QEMU = os.environ.get('QEMU') or shutil.which('qemu-system-x86_64') or 'qemu-system-x86_64'


class Machine:
    def __init__(self, work, name, iso, smp=1, firmware=None, mem=1024):
        self.name = name
        self.log = os.path.join(work, name + '.log')
        self.sock = os.path.join(work, name + '.qmp')
        args = [QEMU, '-m', str(mem), '-display', 'none', '-vga', 'std', '-serial', 'file:' + self.log,
                '-qmp', 'unix:%s,server,nowait' % self.sock, '-accel', 'tcg', '-smp', str(smp),
                '-cdrom', iso, '-boot', 'd', '-audiodev', 'none,id=a0', '-device', 'AC97,audiodev=a0']
        if os.environ.get('QEMU_BIOS'):
            args[1:1] = ['-L', os.environ['QEMU_BIOS']]
        if firmware:
            vars_ = os.path.join(work, name + '-vars.fd')
            open(vars_, 'wb').write(b'\xff' * 540672)
            args += ['-drive', 'if=pflash,format=raw,readonly=on,file=' + firmware]
        self.p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=open(os.path.join(work, name + '.err'), 'w'))
        for _ in range(100):
            if os.path.exists(self.sock) or self.p.poll() is not None:
                break
            time.sleep(0.1)
        if self.p.poll() is not None:
            raise RuntimeError('QEMU did not start: ' + open(os.path.join(work, name + '.err')).read().strip()[:300])
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(self.sock)
        self.f = self.s.makefile('rw')
        self.f.readline()
        self.cmd('qmp_capabilities')

    def cmd(self, c, **a):
        self.f.write(json.dumps({'execute': c, 'arguments': a} if a else {'execute': c}) + '\n')
        self.f.flush()
        while True:
            r = json.loads(self.f.readline())
            if 'event' not in r:
                return r

    def key(self, *keys):
        self.cmd('send-key', keys=[{'type': 'qcode', 'data': k} for k in keys], **{'hold-time': 80})
        time.sleep(0.3)

    def text(self, t):
        for ch in t:
            self.key({' ': 'spc', '.': 'dot'}.get(ch, ch))

    def read_log(self):
        try:
            return open(self.log, errors='replace').read()
        except OSError:
            return ''

    def wait_for(self, pattern, timeout):
        end = time.time() + timeout
        while time.time() < end:
            text = self.read_log()
            if '*** STOP:' in text:
                return 'stop'
            if re.search(pattern, text):
                return 'ok'
            if self.p.poll() is not None:
                return 'exited'
            time.sleep(1)
        return 'timeout'

    def quit(self):
        try:
            self.cmd('quit')
        except Exception:
            pass
        try:
            self.p.wait(10)
        except subprocess.TimeoutExpired:
            self.p.kill()


def run(work, name, iso, **kw):
    m = Machine(work, name, iso, **kw)
    row = {'machine': name, 'boot': '', 'tests': '', 'failed': []}
    try:
        st = m.wait_for(r'Desktop: ready', 240)
        row['boot'] = st
        if st != 'ok':
            return row
        time.sleep(3)
        m.key('t')                                     # Try ApexOS
        time.sleep(20)
        m.key('meta_l', 'r')
        time.sleep(3)
        m.text('cmd')
        m.key('ret')
        time.sleep(8)
        m.text('selftest')
        m.key('ret')
        st = m.wait_for(r'SELFTEST: done', 180)
        log = m.read_log()
        if st != 'ok':
            row['tests'] = st
            return row
        done = re.findall(r'SELFTEST: done, (\d+) passed, (\d+) failed, (\d+) skipped', log)[-1]
        row['tests'] = '%s passed, %s failed, %s skipped' % done
        row['failed'] = re.findall(r'SELFTEST: FAIL (.*)', log)
    finally:
        m.quit()
    return row


def main(argv):
    keep = '--keep' in argv
    argv = [a for a in argv if a != '--keep']
    only = None
    if '--only' in argv:
        i = argv.index('--only')
        only = argv[i + 1]
        del argv[i:i + 2]
    if not argv:
        print(__doc__)
        return 2
    work = tempfile.mkdtemp(prefix='apextest-')
    plans = []
    for iso in argv:
        arch = '64' if 'x86-64' in os.path.basename(iso) else '32'
        tag = 'x86-64' if arch == '64' else 'x86'
        plans.append(('%s-bios-1cpu' % tag, iso, {'smp': 1}))
        plans.append(('%s-bios-2cpu' % tag, iso, {'smp': 2}))
        fw = os.environ.get('OVMF64')
        if fw:
            plans.append(('%s-uefi64' % tag, iso, {'smp': 2, 'firmware': fw}))
        if arch == '32' and os.environ.get('OVMF32'):
            plans.append(('%s-uefi32' % tag, iso, {'smp': 1, 'firmware': os.environ['OVMF32']}))
    rows = []
    for name, iso, kw in plans:
        if only and only not in name:
            continue
        print('running %s ...' % name, flush=True)
        try:
            rows.append(run(work, name, iso, **kw))
        except (OSError, RuntimeError) as e:
            rows.append({'machine': name, 'boot': 'error', 'tests': '', 'failed': [str(e)]})
        print('  %s: boot %s, tests %s' % (name, rows[-1]['boot'], rows[-1]['tests'] or '-'), flush=True)
    print('\n%-18s %-8s %s' % ('Machine', 'Boot', 'Self-tests'))
    bad = 0
    for r in rows:
        print('%-18s %-8s %s' % (r['machine'], r['boot'], r['tests'] or '-'))
        for f in r['failed']:
            print('%-18s %-8s   FAIL %s' % ('', '', f))
        if r['boot'] != 'ok' or not re.search(r'\b0 failed', r['tests']):
            bad += 1
    print('\n%s (logs in %s)' % ('ALL PASSED' if not bad else '%d machine(s) had problems' % bad, work))
    if not keep and not bad:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
