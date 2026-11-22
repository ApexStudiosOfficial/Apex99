#!/bin/sh
# build.sh <out.exe>: the UCRT test, with import libraries made from the .def files here
set -e
cd "$(dirname "$0")"
T=$(mktemp -d)
cat > $T/runtime.def <<D
LIBRARY api-ms-win-crt-runtime-l1-1-0.dll
EXPORTS
_initialize_onexit_table
_register_onexit_function
_execute_onexit_table
_crt_atexit
_configure_narrow_argv
_initialize_narrow_environment
_get_initial_narrow_environment
__p___argc
__p___argv
_set_app_type
_initterm
_initterm_e
_get_narrow_winmain_command_line
exit
_cexit
D
cat > $T/stdio.def <<D
LIBRARY api-ms-win-crt-stdio-l1-1-0.dll
EXPORTS
__acrt_iob_func
__stdio_common_vfprintf
__stdio_common_vsprintf
__stdio_common_vsprintf_s
__stdio_common_vsscanf
__stdio_common_vswprintf
D
cat > $T/misc.def <<D
LIBRARY api-ms-win-crt-string-l1-1-0.dll
EXPORTS
strcmp
strlen
D
cat > $T/heap.def <<D
LIBRARY api-ms-win-crt-heap-l1-1-0.dll
EXPORTS
malloc
free
D
cat > $T/math.def <<D
LIBRARY api-ms-win-crt-math-l1-1-0.dll
EXPORTS
round
roundf
cbrt
fmax
_dclass
D
cat > $T/conv.def <<D
LIBRARY api-ms-win-crt-convert-l1-1-0.dll
EXPORTS
strtod
D
cat > $T/vcrt.def <<D
LIBRARY vcruntime140.dll
EXPORTS
__std_exception_copy
__std_exception_destroy
__std_type_info_name
__std_type_info_compare
_except_handler4_common
_CxxThrowException@8
__std_terminate
__CxxFrameHandler3
memset
memcpy
D
cat > $T/k32.def <<D
LIBRARY kernel32.dll
EXPORTS
InitOnceBeginInitialize@16
InitOnceComplete@12
InitializeSRWLock@4
TryAcquireSRWLockShared@4
ReleaseSRWLockShared@4
CreateMutexExW@16
CreateFileW@28
WriteFile@20
CloseHandle@4
GetFileInformationByHandleEx@16
GetFinalPathNameByHandleW@16
CreateThreadpoolWork@12
SubmitThreadpoolWork@4
WaitForThreadpoolWorkCallbacks@8
CloseThreadpoolWork@4
GetCurrentPackageId@8
GetTickCount64@0
OutputDebugStringA@4
D
for d in runtime stdio misc heap math conv vcrt k32; do llvm-dlltool -m i386 -k -d $T/$d.def -l $T/$d.lib; done
CF="--target=i686-pc-windows-msvc -O1 -fno-builtin -fms-extensions -fno-stack-protector -mno-sse"
clang $CF -c ucrt.c -o $T/ucrt.obj
clang --target=i686-pc-windows-msvc -c eh4.s -o $T/eh4.obj
clang++ $CF -fexceptions -fcxx-exceptions -fno-rtti -c cxx.cpp -o $T/cxx.obj
lld-link /nologo /entry:mainCRTStartup /subsystem:console /nodefaultlib /safeseh:no /base:0x400000 /fixed:no \
    $T/ucrt.obj $T/eh4.obj $T/cxx.obj $T/runtime.lib $T/stdio.lib $T/misc.lib $T/heap.lib $T/math.lib $T/conv.lib $T/vcrt.lib $T/k32.lib /out:"$1"
rm -rf $T
