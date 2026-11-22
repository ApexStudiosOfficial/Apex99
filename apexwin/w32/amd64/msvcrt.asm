; ---------------------------------------------------------------------------
;  msvcrt.asm (x86-64) - the parts of msvcrt.dll that must be assembly
; ---------------------------------------------------------------------------
bits 64
default rel
section .text

global CxxCallWithEbp
global CxxJump
global CxxCallThis
global CxxCallThis1
global CxxCallThis2
global msvcrt__setjmp
global msvcrt__setjmpex
global msvcrt_setjmp
global msvcrt_longjmp

; the x86 C++ exception helpers (crtcxx.c's x86 frame handler; x64 uses w64seh.c)
CxxCallWithEbp:
CxxJump:
CxxCallThis:
CxxCallThis1:
CxxCallThis2:
        ud2

; int _setjmp(jmp_buf b, void *Frame): the x64 _JUMP_BUFFER (Frame, Rbx, Rsp, Rbp, Rsi, Rdi,
; R12-R15, Rip, MxCsr, FpCsr, Xmm6-Xmm15)
msvcrt__setjmp:
msvcrt__setjmpex:
msvcrt_setjmp:
        mov     [rcx], rdx
        mov     [rcx + 0x08], rbx
        lea     rax, [rsp + 8]
        mov     [rcx + 0x10], rax
        mov     [rcx + 0x18], rbp
        mov     [rcx + 0x20], rsi
        mov     [rcx + 0x28], rdi
        mov     [rcx + 0x30], r12
        mov     [rcx + 0x38], r13
        mov     [rcx + 0x40], r14
        mov     [rcx + 0x48], r15
        mov     rax, [rsp]
        mov     [rcx + 0x50], rax
        stmxcsr [rcx + 0x58]
        fnstcw  [rcx + 0x5C]
        movdqu  [rcx + 0x60], xmm6
        movdqu  [rcx + 0x70], xmm7
        movdqu  [rcx + 0x80], xmm8
        movdqu  [rcx + 0x90], xmm9
        movdqu  [rcx + 0xA0], xmm10
        movdqu  [rcx + 0xB0], xmm11
        movdqu  [rcx + 0xC0], xmm12
        movdqu  [rcx + 0xD0], xmm13
        movdqu  [rcx + 0xE0], xmm14
        movdqu  [rcx + 0xF0], xmm15
        xor     eax, eax
        ret

; void longjmp(jmp_buf b, int v)
msvcrt_longjmp:
        mov     eax, edx
        test    eax, eax
        jnz     .nz
        inc     eax
.nz:    mov     rbx, [rcx + 0x08]
        mov     rbp, [rcx + 0x18]
        mov     rsi, [rcx + 0x20]
        mov     rdi, [rcx + 0x28]
        mov     r12, [rcx + 0x30]
        mov     r13, [rcx + 0x38]
        mov     r14, [rcx + 0x40]
        mov     r15, [rcx + 0x48]
        ldmxcsr [rcx + 0x58]
        fldcw   [rcx + 0x5C]
        movdqu  xmm6, [rcx + 0x60]
        movdqu  xmm7, [rcx + 0x70]
        movdqu  xmm8, [rcx + 0x80]
        movdqu  xmm9, [rcx + 0x90]
        movdqu  xmm10, [rcx + 0xA0]
        movdqu  xmm11, [rcx + 0xB0]
        movdqu  xmm12, [rcx + 0xC0]
        movdqu  xmm13, [rcx + 0xD0]
        movdqu  xmm14, [rcx + 0xE0]
        movdqu  xmm15, [rcx + 0xF0]
        mov     rdx, [rcx + 0x50]
        mov     rsp, [rcx + 0x10]
        jmp     rdx
