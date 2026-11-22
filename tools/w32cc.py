#!/usr/bin/env python3
"""
w32cc.py - builds 32-bit Windows programs (for testing ApexOS's Win32 subsystem) with clang
and lld, using the mingw-w64 headers, without any Windows C runtime of its own: the program
links against msvcrt.dll, which ApexOS provides.

Import libraries are made for each program from what it actually imports: the objects'
undefined __imp__ symbols (stdcall-decorated, Name@N) are matched to DLLs with the mingw-w64
.def lists, and llvm-dlltool -k makes libraries that import the undecorated names.

usage: w32cc.py -o out.exe [--console] [-I dir] [-D X] [--sdk DIR] files.c files.rc ...
"""
import argparse, os, re, subprocess, sys, tempfile

def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        sys.stderr.write(' '.join(cmd) + '\n' + r.stdout + r.stderr)
        sys.exit(1)
    return r.stdout

CRT0 = r'''
#include <windows.h>
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int);
int main(int, char **, char **);
extern int __getmainargs(int *, char ***, char ***, int, int *);
extern void _initterm(void (**)(void), void (**)(void));
#undef strtod
__declspec(dllimport) double strtod(const char *, char **);
double __strtod(const char *s, char **e) { return strtod(s, e); }
extern void (*__CTOR_LIST__[])(void);
static int ctors_done;
void __main(void)
{
    int n = 0;
    if (ctors_done) return;
    ctors_done = 1;
    if ((long)__CTOR_LIST__[0] == -1) while (__CTOR_LIST__[n + 1]) n++;
    else n = (int)(long)__CTOR_LIST__[0];
    while (n > 0) __CTOR_LIST__[n--]();
}
static char *skip(char *p)
{
    int q = 0;
    while (*p && (q || (*p != ' ' && *p != '\t'))) { if (*p == '"') q = !q; p++; }
    while (*p == ' ' || *p == '\t') p++;
    return p;
}
#ifndef W32_CONSOLE
void WinMainCRTStartup(void)
{
    STARTUPINFOA si;
    si.cb = sizeof(si);
    GetStartupInfoA(&si);
    ExitProcess(WinMain(GetModuleHandleA(NULL), NULL, skip(GetCommandLineA()), (si.dwFlags & STARTF_USESHOWWINDOW) ? si.wShowWindow : SW_SHOWDEFAULT));
}
#else
void mainCRTStartup(void)
{
    int argc, nm = 0;
    char **argv, **env;
    __getmainargs(&argc, &argv, &env, 0, &nm);
    exit(main(argc, argv, env));
}
#endif
'''

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('-o', required=True)
    ap.add_argument('--console', action='store_true')
    ap.add_argument('--sdk', default='/home/claude/wsdk')
    ap.add_argument('-I', action='append', default=[])
    ap.add_argument('-D', action='append', default=[])
    ap.add_argument('--cflags', default='')
    ap.add_argument('--entry', default=None)
    ap.add_argument('--cxx', action='store_true')
    ap.add_argument('--nocrt', action='store_true')
    ap.add_argument('--x64', action='store_true', help='a 64-bit (x86-64) program')
    ap.add_argument('files', nargs='+')
    a = ap.parse_args()
    inc = os.path.join(a.sdk, 'include')
    tmp = tempfile.mkdtemp(prefix='w32cc')
    defs = ['-D' + d for d in a.D] + ['-I' + i for i in a.I]
    target = 'x86_64-w64-mingw32' if a.x64 else 'i686-w64-mingw32'
    cflags = ['--target=' + target, '-isystem', inc, '-O2', '-fno-stack-protector', '-fno-builtin-printf'] + \
             ([] if a.x64 else ['-mno-sse', '-march=i686']) + ['-w', '-D_WIN32_WINNT=0x0501', '-DWINVER=0x0501', '-D__USE_MINGW_ANSI_STDIO=0',
              '-fno-exceptions', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables'] + defs + a.cflags.split()
    objs = []
    for f in a.files:
        base = os.path.join(tmp, os.path.basename(f) + '.o')
        if f.endswith('.rc'):
            run(['llvm-windres-18', '--target=' + ('pe-x86-64' if a.x64 else 'pe-i386'), '--preprocessor-arg=--target=' + target,
                 '-I', inc, '-I', os.path.dirname(f) or '.'] + [x for i in a.I for x in ('-I', i)] + [x for d in a.D for x in ('-D', d)] + [f, '-o', base])
        else:
            cc = 'clang++' if f.endswith(('.cpp', '.cc', '.cxx')) else 'clang'
            extra = ['-fno-rtti', '-std=c++11'] if cc == 'clang++' else ['-std=gnu99']
            run([cc] + cflags + extra + ['-c', f, '-o', base])
        objs.append(base)
    if not a.nocrt:
        crt = os.path.join(tmp, 'crt0.c')
        open(crt, 'w').write(CRT0)
        run(['clang'] + cflags + (['-DW32_CONSOLE'] if a.console else []) + ['-c', crt, '-o', crt + '.o'])
        objs.append(crt + '.o')
    # what is imported
    syms = set()
    for o in objs:
        for line in run(['llvm-nm', '-u', o]).splitlines():
            s = line.split()[-1]
            syms.add(s)
    imp = set()
    for s in syms:
        if a.x64:
            if s.startswith('__imp_'): imp.add(s[6:])
            elif not s.startswith('_') or s.startswith('__'): imp.add(s)
            else: imp.add(s)
        elif s.startswith('__imp__'): imp.add(s[7:])
        elif s.startswith('_'): imp.add(s[1:])
    # which DLL has each name
    owner = {}
    order = ['kernel32', 'user32', 'gdi32', 'msvcrt', 'advapi32', 'comdlg32', 'comctl32', 'shell32', 'winmm', 'ole32',
             'oleaut32', 'version', 'msimg32', 'shlwapi', 'winspool', 'wsock32', 'ws2_32', 'imm32']
    here = os.path.dirname(os.path.abspath(__file__))
    gen = os.path.join(here, '..', 'build', 'gen', 'w32exports.c')
    if os.path.exists(gen):
        for m in re.finditer(r'\{ "(\w+)", "([^"]+)"', open(gen).read()):
            owner.setdefault(m.group(2), m.group(1))
    for d in order:
        p = os.path.join(a.sdk, 'defs', d + '.def')
        if not os.path.exists(p): continue
        for line in open(p, errors='ignore'):
            line = line.split(';')[0].strip()
            if not line or line.startswith(('LIBRARY', 'EXPORTS')): continue
            name = line.split()[0].split('=')[0]
            name = re.sub(r'@\d+$', '', name)
            owner.setdefault(name, d)
    per = {}
    defined = set()
    for o in objs:
        for line in run(['llvm-nm', '--defined-only', o]).splitlines():
            parts = line.split()
            if len(parts) >= 3 and parts[1] in 'TtDdBbRr': defined.add(parts[2] if a.x64 else (parts[2][1:] if parts[2].startswith('_') else parts[2]))
    for s in sorted(imp):
        bare = re.sub(r'@\d+$', '', s)
        if s in defined or bare in defined: continue
        d = owner.get(bare)
        if not d: continue
        per.setdefault(d, set()).add(s)
    libs = []
    for d, names in per.items():
        dp = os.path.join(tmp, d + '.def')
        with open(dp, 'w') as f:
            f.write('LIBRARY %s.dll\nEXPORTS\n' % d)
            for n in sorted(names): f.write(n + '\n')
        lp = os.path.join(tmp, 'lib%s.a' % d)
        run(['llvm-dlltool', '-m', 'i386:x86-64' if a.x64 else 'i386', '-k', '-d', dp, '-l', lp])
        libs.append(lp)
    entry = a.entry or ('mainCRTStartup' if a.console else 'WinMainCRTStartup')
    if a.x64:
        run(['ld.lld', '-m', 'i386pep', '--subsystem', 'console' if a.console else 'windows', '-e', entry,
             '--image-base', '0x140000000', '--dynamicbase', '--high-entropy-va', '-o', a.o] + objs + libs)
    else:
        run(['ld.lld', '-m', 'i386pe', '--subsystem', 'console' if a.console else 'windows', '-e', '_' + entry,
             '--image-base', '0x400000', '-o', a.o] + objs + libs)
    print('built %s (%s)' % (a.o, ', '.join(sorted(per))))

main()
