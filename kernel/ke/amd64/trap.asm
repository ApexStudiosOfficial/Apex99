; ---------------------------------------------------------------------------
;  trap.asm (x86-64) - kernel entry, interrupt/trap stubs, context switch
;
;  The kernel is linked at 0xFFFFFFFF80100000 (the top 2 GB, which mirrors KSEG0 at
;  0x80000000). Everything runs in ring 0: 64-bit code, and 32-bit Windows and POSIX
;  programs in compatibility mode. An interrupt always enters these 64-bit stubs; the
;  CPU pushes SS:RSP, RFLAGS, CS:RIP whatever mode it came from, and IRETQ goes back.
; ---------------------------------------------------------------------------
bits 64
default rel

section .text

global KiSystemStartup
global KiSwapContext
global KiThreadStartupThunk
global KiTrapStubTable
global KiBootStackTop
extern KiInitializeKernel
extern KiInterruptDispatch
extern KiThreadStartup

; ------------------------------------------------------------------ entry
; APXLDR switches to long mode and jumps here with RDI = LoaderBlock (and a temporary stack).
KiSystemStartup:
        cli
        mov     rsp, KiBootStackTop
        xor     ebp, ebp
        call    KiInitializeKernel
.hang:  cli
        hlt
        jmp     .hang

; ------------------------------------------------------------------ traps
%assign i 0
%rep 256
KiTrap %+ i:
  %if i = 8 || i = 10 || i = 11 || i = 12 || i = 13 || i = 14 || i = 17 || i = 21 || i = 29 || i = 30
  %else
        push    qword 0                 ; no CPU error code: push a dummy
  %endif
        push    qword i
        jmp     KiCommonTrap
  %assign i i + 1
%endrep

; Builds a KTRAP_FRAME (kernel/inc/ke.h) and calls KiInterruptDispatch(PKTRAP_FRAME)
KiCommonTrap:
        push    rax
        push    rcx
        push    rdx
        push    rbx
        push    qword 0                 ; TempEsp
        push    rbp
        push    rsi
        push    rdi
        push    r8
        push    r9
        push    r10
        push    r11
        push    r12
        push    r13
        push    r14
        push    r15
        sub     rsp, 32                 ; Gs, Fs, Es, Ds (saved for the record, never reloaded)
        mov     eax, ds
        mov     [rsp + 24], rax
        mov     eax, es
        mov     [rsp + 16], rax
        mov     eax, fs
        mov     [rsp + 8], rax
        mov     eax, gs
        mov     [rsp + 0], rax
        mov     eax, 0x10               ; flat data, as 32-bit code may have left anything in DS/ES
        mov     ds, eax
        mov     es, eax
        cld
        mov     rdi, rsp
        mov     rbx, rsp
        and     rsp, -16
        call    KiInterruptDispatch
        mov     rsp, rbx
        mov     rax, [rsp + 24]         ; a 32-bit program's DS/ES come back as they were
        mov     ds, eax
        mov     rax, [rsp + 16]
        mov     es, eax
        add     rsp, 32
        pop     r15
        pop     r14
        pop     r13
        pop     r12
        pop     r11
        pop     r10
        pop     r9
        pop     r8
        pop     rdi
        pop     rsi
        pop     rbp
        add     rsp, 8
        pop     rbx
        pop     rdx
        pop     rcx
        pop     rax
        add     rsp, 16                 ; vector + error code
        iretq

; ------------------------------------------------------------------ context switch
; VOID KiSwapContext(ULONG_PTR *OldRspSave, ULONG_PTR NewRsp)
; Saves the callee-saved registers, RFLAGS and the FS/GS selectors and bases on the old
; stack, switches stacks. (32-bit Windows programs keep their TEB selector in FS, POSIX
; threads their TLS selector in GS; 64-bit Windows programs have their TEB in GS's base.)
KiSwapContext:
        push    rbp
        push    rbx
        push    r12
        push    r13
        push    r14
        push    r15
        pushfq
        mov     rax, rdi
        mov     r8, rsi
        mov     ecx, 0xC0000100         ; FS_BASE
        rdmsr
        shl     rdx, 32
        or      rax, rdx
        mov     r9, rax
        mov     ecx, 0xC0000101         ; GS_BASE
        rdmsr
        shl     rdx, 32
        or      rax, rdx
        push    rax                     ; gs base
        push    r9                      ; fs base
        xor     eax, eax
        mov     ax, gs
        push    rax
        mov     ax, fs
        push    rax
        mov     [rdi], rsp
        mov     rsp, r8
        pop     rax
        mov     fs, eax
        pop     rax
        mov     gs, eax
        pop     rax                     ; fs base
        mov     rdx, rax
        shr     rdx, 32
        mov     ecx, 0xC0000100
        wrmsr
        pop     rax                     ; gs base
        mov     rdx, rax
        shr     rdx, 32
        mov     ecx, 0xC0000101
        wrmsr
        popfq
        pop     r15
        pop     r14
        pop     r13
        pop     r12
        pop     rbx
        pop     rbp
        ret

; First code a new thread runs (its initial stack "returns" here, 16-byte aligned).
KiThreadStartupThunk:
        xor     ebp, ebp
        call    KiThreadStartup
.dead:  cli
        hlt
        jmp     .dead

section .data
align 8
KiTrapStubTable:
%assign i 0
%rep 256
        dq      KiTrap %+ i
  %assign i i + 1
%endrep

section .bss
alignb 16
KiBootStack:
        resb    32768
KiBootStackTop:
