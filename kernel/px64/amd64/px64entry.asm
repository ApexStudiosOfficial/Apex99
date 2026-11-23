; ---------------------------------------------------------------------------
;  px64entry.asm - how 64-bit Linux programs (kernel/px64, Milestone 39) enter
;  and leave ApexOS. They're the one thing in ApexOS that runs in ring 3, so an
;  interrupt never lands on a stack page the program hasn't touched yet. Returns
;  are iretq, which restores every register, RFLAGS, RSP and RIP from the frame
;  (so signal delivery and rt_sigreturn can rewrite them).
; ---------------------------------------------------------------------------
bits 64
default rel
section .text

global Px64SyscallEntry
global Px64EnterProgram
global Px64CallOnStack
extern P64SystemCall
extern KiPx64KernelRsp

section .bss
P64UserRsp: resq 1                      ; one processor runs these programs: interrupts are off here
section .text

; Programs run in ring 3 (code 5Bh, stack 23h), so every interrupt and fault arrives on the
; thread's kernel stack (TSS.RSP0). syscall doesn't switch stacks: this does, then builds a
; P64_REGS (an iretq frame at its end) there.
; syscall: RCX = return RIP, R11 = RFLAGS, interrupts off (IA32_FMASK)
Px64SyscallEntry:
        mov     [rel P64UserRsp], rsp
        mov     rsp, [rel KiPx64KernelRsp]
        push    0x23                    ; ss
        push    qword [rel P64UserRsp]  ; rsp
        push    r11                     ; rflags
        push    0x5B                    ; cs
        push    rcx                     ; rip
        push    rax
        push    rbx
        push    rcx
        push    rdx
        push    rsi
        push    rdi
        push    rbp
        push    r8
        push    r9
        push    r10
        push    r11
        push    r12
        push    r13
        push    r14
        push    r15
        mov     rdi, rsp                ; P64_REGS *
        cld
        sti
        call    P64SystemCall
        cli
Px64Resume:
        pop     r15
        pop     r14
        pop     r13
        pop     r12
        pop     r11
        pop     r10
        pop     r9
        pop     r8
        pop     rbp
        pop     rdi
        pop     rsi
        pop     rdx
        pop     rcx
        pop     rbx
        pop     rax
        iretq

; VOID Px64EnterProgram(P64_REGS *Regs): the thread starts (or continues) with these registers
Px64EnterProgram:
        cli
        mov     rsp, rdi
        jmp     Px64Resume

; VOID Px64CallOnStack(PVOID Func, ULONG_PTR Arg, ULONG_PTR StackTop): Func(Arg) on another stack, never returns
Px64CallOnStack:
        mov     rax, rdi
        mov     rsp, rdx
        and     rsp, -16
        mov     rdi, rsi
        sti
        call    rax
.dead:  hlt
        jmp     .dead
