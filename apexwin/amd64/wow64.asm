; ---------------------------------------------------------------------------
;  wow64.asm (x86-64) - switching between 64-bit code and 32-bit code
;  (compatibility mode, code segment 18h) for WoW64 (apexwin/wow64.c)
; ---------------------------------------------------------------------------
bits 64
default rel
section .text

global WowCall32
global WowThunkEntry
global WowReturn64
extern WowDispatch
extern WowReturnStub

; ULONGLONG WowCall32(ULONG Fn, const ULONG *Args, ULONG Count)
; Calls 32-bit code (cdecl or stdcall) on the current stack, which is in the low 4 GB. EBX
; (which every x86 convention preserves) carries this frame across; the 32-bit code returns
; into WowReturnStub, which jumps far back to WowReturn64. Result: EDX:EAX.
WowCall32:
        push    rbp
        push    rbx
        push    r12
        push    r13
        push    r14
        push    r15
        sub     rsp, 8
        mov     r12, rsp                ; this frame
        mov     eax, edx
        shl     eax, 2
        add     eax, 16
        mov     rbx, rsp
        sub     rbx, rax
        and     rbx, -16                ; the 32-bit stack: [return][args...]
        ; claim it before writing to it: an interrupt pushes its frame just below RSP, and before
        ; Milestone 31 the arguments were written there first, so a timer interrupt landing
        ; between the two could wipe them (32-bit programs on x86-64 stopping with 0x50 now and then)
        mov     rsp, rbx
        mov     eax, [WowReturnStub]
        mov     [rsp], eax
        xor     ecx, ecx
.copy:  cmp     ecx, edx
        jae     .go
        mov     eax, [rsi + rcx * 4]
        mov     [rsp + 4 + rcx * 4], eax
        inc     ecx
        jmp     .copy
.go:    mov     ebx, r12d
        mov     eax, edi
        push    qword 0x18
        push    rax
        o64 retf

WowReturn64:
        mov     esp, ebx                ; back to this frame (zero-extended)
        mov     eax, eax
        shl     rdx, 32
        or      rax, rdx
        add     rsp, 8
        pop     r15
        pop     r14
        pop     r13
        pop     r12
        pop     rbx
        pop     rbp
        ret

; 32-bit code called an import: its stub pushed the import's number and jumped far here.
; Stack (32-bit): [number][return][args...]
WowThunkEntry:
        mov     esp, esp
        push    rsi
        push    rdi
        push    r12
        mov     r12, rsp
        mov     edi, [rsp + 24]         ; the number
        lea     rsi, [rsp + 32]         ; the arguments
        and     rsp, -16
        cld
        call    WowDispatch             ; rax = result, rdx = extra bytes the callee pops
        mov     rsp, r12
        pop     r12
        pop     rdi
        pop     rsi
        mov     rcx, rdx
        mov     rdx, rax
        shr     rdx, 32
        mov     r8d, [rsp + 4]          ; the return address
        add     rsp, rcx
        mov     [rsp], r8d
        mov     dword [rsp + 4], 0x18
        retf                            ; 32-bit far return: EIP, CS
