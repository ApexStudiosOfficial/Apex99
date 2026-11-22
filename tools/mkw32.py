#!/usr/bin/env python3
"""
mkw32.py - the Win32 subsystem's export table.

Every function (and variable) in apexwin/w32/*.c named <dll>_<Name> is an export of that
DLL: kernel32_CreateFileA is KERNEL32.DLL!CreateFileA. Names that aren't C identifiers
(C++ names in msvcrt) and exports by number come from the tables below.

writes gen/w32exports.c:  W32Exports[] = { "kernel32", "CreateFileA", kernel32_CreateFileA, ordinal }, sorted

usage: mkw32.py <gen dir> <source files...>
"""
import os, re, sys

DLLS = ['kernel32', 'user32', 'gdi32', 'msvcrt', 'comdlg32', 'shell32', 'advapi32', 'winmm', 'comctl32', 'ole32',
        'oleaut32', 'version', 'msimg32', 'imm32', 'shlwapi', 'ntdll', 'uxtheme', 'winspool', 'mpr', 'wsock32',
        'ws2_32', 'ddraw', 'dsound', 'dinput', 'olepro32', 'msacm32', 'hhctrl', 'riched20', 'riched32', 'psapi',
        'setupapi', 'wininet', 'urlmon', 'rpcrt4', 'gdiplus', 'secur32', 'crypt32', 'opengl32', 'glu32', 'dbghelp',
        'userenv', 'powrprof', 'netapi32', 'iphlpapi', 'dwmapi', 'oledlg', 'msvfw32', 'avifil32', 'lz32', 'dciman32', 'shcore',
        'sensapi', 'wintrust', 'bcrypt', 'xinput']

# exports whose names aren't C identifiers: export name -> C name
OLDNAMES = set('''access chdir chmod chsize close creat cwait dup dup2 ecvt eof execl execle execlp execv execve execvp
fcvt fdopen fileno filelength gcvt getch getche getcwd getpid isatty itoa kbhit lseek ltoa memccpy memicmp mkdir
mktemp open putch putenv read rmdir setmode sopen spawnl spawnle spawnlp spawnv spawnve spawnvp stat strcmpi strdup
stricmp strlwr strnicmp strnset strrev strset strupr swab tell tempnam tzset ultoa umask ungetch unlink utime wcsdup
wcsicmp wcsnicmp wcslwr wcsupr write fstat ftime hypot j0 j1 jn y0 y1 yn cabs fpreset wcsicoll stricoll
getw putw rmtmp fcloseall flushall'''.split())

ALIASES = {
    'msvcrt': {
        '??2@YAPAXI@Z': 'msvcrt_operator_new',
        '??3@YAXPAX@Z': 'msvcrt_operator_delete',
        '??_U@YAPAXI@Z': 'msvcrt_operator_new_array',
        '??_V@YAXPAX@Z': 'msvcrt_operator_delete_array',
        '??1type_info@@UAE@XZ': 'msvcrt_type_info_dtor',
        '?terminate@@YAXXZ': 'msvcrt_terminate',
        '?set_terminate@@YAP6AXXZP6AXXZ@Z': 'msvcrt_set_terminate',
        '?set_unexpected@@YAP6AXXZP6AXXZ@Z': 'msvcrt_set_unexpected',
        '?_set_new_handler@@YAP6AHI@ZP6AHI@Z@Z': 'msvcrt_set_new_handler',
        '?_query_new_handler@@YAP6AHI@ZXZ': 'msvcrt_query_new_handler',
        '?_set_new_mode@@YAHH@Z': 'msvcrt__set_new_mode',
        '??0exception@@QAE@ABQBD@Z': 'msvcrt_exception_ctor_str',
        '??0exception@@QAE@ABV0@@Z': 'msvcrt_exception_copy',
        '??0exception@@QAE@XZ': 'msvcrt_exception_ctor',
        '??1exception@@UAE@XZ': 'msvcrt_exception_dtor',
        '??4exception@@QAEAAV0@ABV0@@Z': 'msvcrt_exception_assign',
        '?what@exception@@UBEPBDXZ': 'msvcrt_exception_what',
        '??_7exception@@6B@': 'msvcrt_exception_vtable',
        '??_7type_info@@6B@': 'msvcrt_type_info_vtable',
        '?name@type_info@@QBEPBDXZ': 'msvcrt_type_info_name',
        '?raw_name@type_info@@QBEPBDXZ': 'msvcrt_type_info_raw_name',
        '??8type_info@@QBEHABV0@@Z': 'msvcrt_type_info_eq',
        '??9type_info@@QBEHABV0@@Z': 'msvcrt_type_info_ne',
        '?before@type_info@@QBEHABV0@@Z': 'msvcrt_type_info_before',
    },
}

# the same functions under their 64-bit Visual C++ names (pointers are PEA/QEAA: "E" is __ptr64)
ALIASES64 = {
    'msvcrt': {
        '??2@YAPEAX_K@Z': 'msvcrt_operator_new',
        '??3@YAXPEAX@Z': 'msvcrt_operator_delete',
        '??3@YAXPEAX_K@Z': 'msvcrt_operator_delete',
        '??_U@YAPEAX_K@Z': 'msvcrt_operator_new_array',
        '??_V@YAXPEAX@Z': 'msvcrt_operator_delete_array',
        '??_V@YAXPEAX_K@Z': 'msvcrt_operator_delete_array',
        '??1type_info@@UEAA@XZ': 'msvcrt_type_info_dtor',
        '?terminate@@YAXXZ': 'msvcrt_terminate',
        '?set_terminate@@YAP6AXXZP6AXXZ@Z': 'msvcrt_set_terminate',
        '?set_unexpected@@YAP6AXXZP6AXXZ@Z': 'msvcrt_set_unexpected',
        '?_set_new_handler@@YAP6AH_K@ZP6AH_K@Z@Z': 'msvcrt_set_new_handler',
        '?_query_new_handler@@YAP6AH_K@ZXZ': 'msvcrt_query_new_handler',
        '?_set_new_mode@@YAHH@Z': 'msvcrt__set_new_mode',
        '??0exception@@QEAA@AEBQEBD@Z': 'msvcrt_exception_ctor_str',
        '??0exception@@QEAA@AEBV0@@Z': 'msvcrt_exception_copy',
        '??0exception@@QEAA@XZ': 'msvcrt_exception_ctor',
        '??1exception@@UEAA@XZ': 'msvcrt_exception_dtor',
        '??4exception@@QEAAAEAV0@AEBV0@@Z': 'msvcrt_exception_assign',
        '?what@exception@@UEBAPEBDXZ': 'msvcrt_exception_what',
        '??_7exception@@6B@': 'msvcrt_exception_vtable',
        '??_7type_info@@6B@': 'msvcrt_type_info_vtable',
        '?name@type_info@@QEBAPEBDXZ': 'msvcrt_type_info_name',
        '?raw_name@type_info@@QEBAPEBDXZ': 'msvcrt_type_info_raw_name',
        '??8type_info@@QEBA_NAEBV0@@Z': 'msvcrt_type_info_eq',
        '??9type_info@@QEBA_NAEBV0@@Z': 'msvcrt_type_info_ne',
        '?before@type_info@@QEBA_NAEBV0@@Z': 'msvcrt_type_info_before',
    },
}

# exports by number: dll -> { ordinal: name }
ORDINALS = {
    'comctl32': {17: 'InitCommonControls', 2: 'MenuHelp', 4: 'GetEffectiveClientRect', 6: 'CreateStatusWindowA',
                 7: 'CreateToolbar', 8: 'CreateMappedBitmap', 13: 'MakeDragList', 14: 'LBItemFromPt', 15: 'DrawInsert',
                 16: 'CreateUpDownControl', 236: 'Str_SetPtrW', 71: 'Alloc', 73: 'Free', 340: 'DPA_Create',
                 328: 'DSA_Create', 410: 'SetWindowSubclass', 411: 'GetWindowSubclass', 412: 'RemoveWindowSubclass',
                 413: 'DefSubclassProc', 380: 'LoadIconMetric', 381: 'LoadIconWithScaleDown'},
    'shell32': {680: 'IsUserAnAdmin', 165: 'SHCreateDirectory', 155: 'ILFree', 195: 'SHFree', 196: 'SHAlloc',
                100: 'RestartDialog', 60: 'ExitWindowsDialog', 61: 'RunFileDlg', 62: 'PickIconDlg', 162: 'SHSimpleIDListFromPath'},
    'oleaut32': {2: 'SysAllocString', 4: 'SysAllocStringLen', 6: 'SysFreeString', 7: 'SysStringLen', 8: 'VariantInit',
                 9: 'VariantClear', 10: 'VariantCopy', 12: 'VariantChangeType', 3: 'SysReAllocString', 5: 'SysReAllocStringLen',
                 149: 'SysStringByteLen', 150: 'SysAllocStringByteLen', 147: 'VariantChangeTypeEx', 161: 'LoadTypeLib',
                 162: 'LoadRegTypeLib', 163: 'RegisterTypeLib', 200: 'GetErrorInfo', 201: 'SetErrorInfo', 202: 'CreateErrorInfo'},
    'wsock32': {1: 'accept', 2: 'bind', 3: 'closesocket', 4: 'connect', 5: 'getpeername', 6: 'getsockname', 7: 'getsockopt',
                8: 'htonl', 9: 'htons', 10: 'inet_addr', 11: 'inet_ntoa', 12: 'ioctlsocket', 13: 'listen', 14: 'ntohl',
                15: 'ntohs', 16: 'recv', 17: 'recvfrom', 18: 'select', 19: 'send', 20: 'sendto', 21: 'setsockopt',
                22: 'shutdown', 23: 'socket', 51: 'gethostbyaddr', 52: 'gethostbyname', 55: 'getservbyname', 57: 'gethostname',
                111: 'WSAGetLastError', 112: 'WSASetLastError', 115: 'WSAStartup', 116: 'WSACleanup', 151: '__WSAFDIsSet'},
}
ORDINALS['ws2_32'] = ORDINALS['wsock32']
ORDINALS['xinput'] = {2: 'XInputGetState', 3: 'XInputSetState', 4: 'XInputGetCapabilities', 5: 'XInputEnable',
                      7: 'XInputGetBatteryInformation', 8: 'XInputGetKeystroke', 100: 'XInputGetStateEx'}
ORDINALS['dsound'] = {1: 'DirectSoundCreate', 2: 'DirectSoundEnumerateA', 3: 'DirectSoundEnumerateW', 4: 'DllCanUnloadNow',
                      6: 'DirectSoundCaptureCreate', 7: 'DirectSoundCaptureEnumerateA', 8: 'DirectSoundCaptureEnumerateW',
                      11: 'DirectSoundCreate8', 12: 'DirectSoundCaptureCreate8'}

FUNC = re.compile(r'^(?!static\b|extern\b|typedef\b|#|return\b)[A-Za-z_][\w \*]*?\b(' + '|'.join(DLLS) + r')_(\w+)\s*\(', re.M)
DATA = re.compile(r'^(?!static\b|extern\b|typedef\b|#)[A-Za-z_][\w \*]*?\b(' + '|'.join(DLLS) + r')_(\w+)\s*(\[[^\]]*\])?\s*(=[^;]*)?;', re.M)


def strip_comments(t):
    t = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), t, flags=re.S)
    return re.sub(r'//[^\n]*', '', t)


def arch_filter(text, is64):
    """drop what #ifdef __x86_64__ / #ifndef __x86_64__ leave out for this architecture"""
    out, stack = [], []
    for line in text.split('\n'):
        d = line.strip()
        if d.startswith('#ifdef __x86_64__'): stack.append(is64); out.append(''); continue
        if d.startswith('#ifndef __x86_64__'): stack.append(not is64); out.append(''); continue
        if d.startswith('#if'): stack.append(None); out.append(line); continue
        if d.startswith('#else') and stack:
            if stack[-1] is not None: stack[-1] = not stack[-1]; out.append(''); continue
        if d.startswith('#endif') and stack:
            v = stack.pop()
            if v is not None: out.append(''); continue
        out.append(line if all(v is not False for v in stack) else '')
    return '\n'.join(out)

def main():
    args = sys.argv[1:]
    is64 = False
    if args and args[0] == '--x86-64': is64 = True; args = args[1:]
    gen = args[0]
    funcs, data = {}, {}
    for path in args[1:]:
        if path.endswith('.asm'):
            for line in open(path):
                m = re.match(r'^(?:global\s+)?(' + '|'.join(DLLS) + r')_(\w+)(?::|\s*$)', line)
                if m: funcs[(m.group(1), m.group(2))] = '%s_%s' % (m.group(1), m.group(2))
            continue
        t = arch_filter(strip_comments(open(path).read()), is64)
        for line in t.split('\n'):
            m = FUNC.match(line)
            if m and not line.rstrip().endswith(';'):
                funcs[(m.group(1), m.group(2))] = '%s_%s' % (m.group(1), m.group(2))
                continue
            m = DATA.match(line)
            if m and '(' not in line.split('=')[0]:
                data[(m.group(1), m.group(2))] = '%s_%s' % (m.group(1), m.group(2))
    entries = {}
    for (dll, name), sym in list(funcs.items()) + list(data.items()):
        entries[(dll, name)] = sym
    # the aliases: drop the C name, add the real one
    csyms = set(entries.values())
    # POSIX names without the leading underscore (oldnames.lib behaviour)
    for (dll, export), sym in list(entries.items()):
        if dll == 'msvcrt' and export.startswith('_') and not export.startswith('__') and export[1:] not in [e for d, e in entries if d == 'msvcrt']:
            if export[1:] in OLDNAMES:
                entries[(dll, export[1:])] = sym
    for dll, tab in (ALIASES64 if is64 else ALIASES).items():
        for export, sym in tab.items():
            if sym in csyms:
                for k in [k for k, v in entries.items() if v == sym and k[1] == sym[len(dll) + 1:]]:
                    del entries[k]
                entries[(dll, export)] = sym
    # wsock32 is ws2_32 under its old name: the same functions and ordinals
    for (dll, name), sym in list(entries.items()):
        if dll == 'ws2_32' and ('wsock32', name) not in entries:
            entries[('wsock32', name)] = sym
    ords = {}
    for dll, tab in ORDINALS.items():
        for o, name in tab.items():
            ords[(dll, name)] = o
    os.makedirs(gen, exist_ok=True)
    out = ['/* generated by tools/mkw32.py */', 'typedef struct { const char *Dll, *Name; void *Address; unsigned short Ordinal; } W32_EXPORT;']
    for sym in sorted(set(entries.values())):
        out.append('extern char %s[];' % sym)
    out.append('const W32_EXPORT W32Exports[] = {')
    for (dll, name) in sorted(entries, key=lambda k: (k[0], k[1])):
        out.append('    { "%s", "%s", %s, %d },' % (dll, name, entries[(dll, name)], ords.get((dll, name), 0)))
    out.append('};')
    out.append('const unsigned W32ExportCount = %d;' % len(entries))
    open(os.path.join(gen, 'w32exports.c'), 'w').write('\n'.join(out) + '\n')
    per = {}
    for dll, _ in entries:
        per[dll] = per.get(dll, 0) + 1
    print('w32exports: %d exports (%s)' % (len(entries), ', '.join('%s %d' % kv for kv in sorted(per.items()))))


main()
