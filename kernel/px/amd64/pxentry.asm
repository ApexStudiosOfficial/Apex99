; ---------------------------------------------------------------------------
;  pxentry.asm (x86-64) - how 32-bit POSIX programs, running in compatibility
;  mode (code segment 18h), reach the Px dispatcher and ApexOS's functions,
;  and how their threads start and crash (see pxwow.c)
; ---------------------------------------------------------------------------
bits 64
default rel
section .text

global PxSystemCallEntry
global PxInt80Entry
global PxRunOnStack
global PxCrashStub
global PxCallOnStack
global PxWowSyscall64
global PxWowThunkEntry
global PxWowReturned64
global PxCallSysV
extern PxCrashStack
extern PxCrashed
extern PxStackReturned
extern PxSystemCall
extern PxWowDispatch
extern PxWowReturnStub

; nothing 64-bit calls this: the programs' AT_SYSINFO is the 32-bit stub (pxwow.c)
PxSystemCallEntry:
        mov     rax, -38
        ret

; the Linux i386 registers -> PX_FRAME { eax, ebx, ecx, edx, esi, edi, ebp } on the stack
%macro SAVE_FRAME 0
        sub     rsp, 32
        mov     [rsp], eax
        mov     [rsp + 4], ebx
        mov     [rsp + 8], ecx
        mov     [rsp + 12], edx
        mov     [rsp + 16], esi
        mov     [rsp + 20], edi
        mov     [rsp + 24], ebp
%endmacro
%macro RESTORE_FRAME 0
        mov     ebx, [rsp + 4]
        mov     ecx, [rsp + 8]
        mov     edx, [rsp + 12]
        mov     esi, [rsp + 16]
        mov     edi, [rsp + 20]
        mov     ebp, [rsp + 24]
        add     rsp, 32
%endmacro

; reached by "call far 08:PxWowSyscall64" from the 32-bit system call stub
PxWowSyscall64:
        mov     esp, esp
        SAVE_FRAME
        push    rbx
        mov     rbx, rsp
        lea     rdi, [rsp + 8]
        and     rsp, -16
        cld
        call    PxSystemCall
        mov     rsp, rbx
        pop     rbx
        RESTORE_FRAME
        retf                            ; 32-bit far return: EIP, CS

; int 80h (musl uses it before its thread pointer is set)
PxInt80Entry:
        SAVE_FRAME
        push    rbx
        mov     rbx, rsp
        lea     rdi, [rsp + 8]
        and     rsp, -16
        cld
        call    PxSystemCall
        mov     rsp, rbx
        pop     rbx
        RESTORE_FRAME
        iretq

; a 32-bit program called an import: its stub pushed the import's number and jumped far here.
; Stack (32-bit): [number][return][args...] (cdecl: the caller removes the arguments)
PxWowThunkEntry:
        mov     esp, esp
        push    rsi
        push    rdi
        push    r12
        mov     r12, rsp
        mov     edi, [rsp + 24]         ; the number
        lea     rsi, [rsp + 32]         ; the arguments
        and     rsp, -16
        cld
        call    PxWowDispatch
        mov     rsp, r12
        pop     r12
        pop     rdi
        pop     rsi
        mov     rdx, rax
        shr     rdx, 32
        mov     ecx, [rsp + 4]          ; the return address
        mov     [rsp], ecx
        mov     dword [rsp + 4], 0x18
        retf

; ULONGLONG PxCallSysV(PVOID Fn, const ULONGLONG *Ints, const ULONGLONG *Xmm, ULONG StackCount, const ULONGLONG *Stack)
PxCallSysV:
        push    rbp
        mov     rbp, rsp
        push    rbx
        push    r12
        mov     r11, rdi
        mov     r10, rsi
        mov     rbx, rdx
        mov     eax, ecx
        lea     rax, [rax * 8 + 15]
        and     rax, -16
        sub     rsp, rax
        and     rsp, -16
        xor     edx, edx
.copy:  cmp     edx, ecx
        jae     .regs
        mov     rax, [r8 + rdx * 8]
        mov     [rsp + rdx * 8], rax
        inc     edx
        jmp     .copy
.regs:  movq    xmm0, [rbx]
        movq    xmm1, [rbx + 8]
        movq    xmm2, [rbx + 16]
        movq    xmm3, [rbx + 24]
        movq    xmm4, [rbx + 32]
        movq    xmm5, [rbx + 40]
        movq    xmm6, [rbx + 48]
        movq    xmm7, [rbx + 56]
        mov     rdi, [r10]
        mov     rsi, [r10 + 8]
        mov     rdx, [r10 + 16]
        mov     rcx, [r10 + 24]
        mov     r8, [r10 + 32]
        mov     r9, [r10 + 40]
        mov     eax, 8
        call    r11
        lea     rsp, [rbp - 16]
        pop     r12
        pop     rbx
        pop     rbp
        ret

; VOID PxRunOnStack(PVOID Func, PVOID Arg, PVOID StackTop): calls the 32-bit Func(Arg) on the
; program's own stack; if it returns, PxStackReturned(result) ends the thread.
PxRunOnStack:
        mov     rsp, rdx
        and     rsp, -16
        sub     rsp, 20                 ; [return][arg], (esp + 4) 16-byte aligned as i386 code wants
        mov     eax, [PxWowReturnStub]
        mov     [rsp], eax
        mov     [rsp + 4], esi
        xor     ebp, ebp
        push    qword 0x18
        push    rdi
        o64 retf

; the 32-bit thread function returned (its return stub jumped far here)
PxWowReturned64:
        mov     esp, esp
        and     rsp, -16
        mov     edi, eax
        cld
        call    PxStackReturned
.dead:  hlt
        jmp     .dead

; where a crashed program's thread goes (PxProgramFault): its own kernel stack, then PxCrashed
PxCrashStub:
        cld
        and     rsp, -16
        call    PxCrashStack
        mov     rsp, rax
        xor     ebp, ebp
        and     rsp, -16
        call    PxCrashed
.hang:  hlt
        jmp     .hang

; VOID PxCallOnStack(PVOID Fn, ULONG_PTR A, ULONG_PTR B, ULONG_PTR Stack): Fn(A, B) on Stack; never returns
PxCallOnStack:
        mov     rsp, rcx
        and     rsp, -16
        xor     ebp, ebp
        mov     rax, rdi
        mov     rdi, rsi
        mov     rsi, rdx
        call    rax
.dead:  hlt
        jmp     .dead
