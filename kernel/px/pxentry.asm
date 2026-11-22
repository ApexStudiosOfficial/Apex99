; ---------------------------------------------------------------------------
;  pxentry.asm - how POSIX programs reach the Px dispatcher
;
;  musl calls the vDSO address it was given (AT_SYSINFO) with the Linux i386
;  system call registers: eax = number, ebx/ecx/edx/esi/edi/ebp = arguments.
;  Early on (before its thread pointer is set) it uses int 0x80 instead.
;  Every register but eax comes back unchanged, as on Linux.
; ---------------------------------------------------------------------------
bits 32
section .text

global PxSystemCallEntry
global PxInt80Entry
global PxRunOnStack
global PxCrashStub
global PxCallOnStack
extern PxCrashStack
extern PxCrashed
extern PxSystemCall
extern PxStackReturned

PxSystemCallEntry:
        push    ebp
        push    edi
        push    esi
        push    edx
        push    ecx
        push    ebx
        push    eax
        mov     eax, esp
        cld
        push    eax
        call    PxSystemCall
        add     esp, 8
        pop     ebx
        pop     ecx
        pop     edx
        pop     esi
        pop     edi
        pop     ebp
        ret

PxInt80Entry:
        push    ebp
        push    edi
        push    esi
        push    edx
        push    ecx
        push    ebx
        push    eax
        mov     eax, esp
        cld
        push    eax
        call    PxSystemCall
        add     esp, 8
        pop     ebx
        pop     ecx
        pop     edx
        pop     esi
        pop     edi
        pop     ebp
        iretd

; VOID PxRunOnStack(PVOID Func, PVOID Arg, PVOID StackTop): calls Func(Arg) on the
; program's own stack; if it returns, PxStackReturned(result) ends the thread.
PxRunOnStack:
        mov     eax, [esp + 4]
        mov     ecx, [esp + 8]
        mov     edx, [esp + 12]
        mov     esp, edx
        xor     ebp, ebp
        sub     esp, 12
        push    ecx
        call    eax
        sub     esp, 8
        push    eax
        call    PxStackReturned
.dead:  hlt
        jmp     .dead

; PxCrashStub: where a program's thread goes after a fault (PxProgramFault): onto the
; thread's kernel stack (the program's own may be what broke), then PxCrashed ends it.
PxCrashStub:
        cld
        call    PxCrashStack
        mov     esp, eax
        xor     ebp, ebp
        call    PxCrashed
.hang:  hlt
        jmp     .hang

; VOID PxCallOnStack(PVOID Fn, ULONG_PTR A, ULONG_PTR B, ULONG_PTR Stack): Fn(A, B) on Stack; never returns
PxCallOnStack:
        mov     eax, [esp + 4]
        mov     ecx, [esp + 8]
        mov     edx, [esp + 12]
        mov     esp, [esp + 16]
        xor     ebp, ebp
        sub     esp, 8
        push    edx
        push    ecx
        call    eax
.dead:  hlt
        jmp     .dead
