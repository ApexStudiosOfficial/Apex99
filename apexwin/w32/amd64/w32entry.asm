; ---------------------------------------------------------------------------
;  w32entry.asm (x86-64) - the Win32 subsystem's stack and register work for
;  64-bit Windows programs (the Microsoft x64 calling convention: RCX, RDX, R8, R9,
;  32 bytes of home space above the return address, RSP 16-byte aligned at a call)
;
;  The kernel side is System V (RDI, RSI, RDX, RCX, R8, R9).
; ---------------------------------------------------------------------------
bits 64
default rel
section .text

global W32RunOnStack
global W32ExceptionStub
global W32Continue
global W32KillStub
global W32LeaveStack
global W32CallDllMain
global W32CallHandler
extern W32ThreadReturned
extern W32DispatchFault
extern W32Killed

; VOID W32RunOnStack(PVOID Func, PVOID Arg, PVOID StackTop): Func(Arg) (Win64), on that stack
W32RunOnStack:
        mov     rsp, rdx
        and     rsp, -16
        xor     ebp, ebp
        sub     rsp, 32
        mov     rcx, rsi
        call    rdi
        mov     edi, eax
        and     rsp, -16
        call    W32ThreadReturned
.dead:  hlt
        jmp     .dead

W32ExceptionStub:
        cld
        and     rsp, -16
        call    W32DispatchFault
.dead:  hlt
        jmp     .dead

W32KillStub:
        cld
        and     rsp, -16
        call    W32Killed
.dead:  hlt
        jmp     .dead

; VOID W32Continue(PCONTEXT Ctx): every integer register, RFLAGS, RSP, RIP and the
; x87/SSE state (FltSave) from an x64 CONTEXT
W32Continue:
        mov     rbx, rdi
        mov     rax, [rbx + 0x98]       ; the stack it continues on
        sub     rax, 32
        mov     rcx, [rbx + 0xF8]
        mov     [rax + 24], rcx         ; rip
        mov     ecx, [rbx + 0x44]
        and     ecx, ~0x100             ; no single-stepping
        or      ecx, 0x200              ; interrupts on
        mov     [rax + 16], rcx         ; rflags
        mov     rcx, [rbx + 0x78]
        mov     [rax + 8], rcx          ; rax
        mov     rcx, [rbx + 0x90]
        mov     [rax + 0], rcx          ; rbx
        fxrstor64 [rbx + 0x100]
        mov     rcx, [rbx + 0x80]
        mov     rdx, [rbx + 0x88]
        mov     rbp, [rbx + 0xA0]
        mov     rsi, [rbx + 0xA8]
        mov     rdi, [rbx + 0xB0]
        mov     r8,  [rbx + 0xB8]
        mov     r9,  [rbx + 0xC0]
        mov     r10, [rbx + 0xC8]
        mov     r11, [rbx + 0xD0]
        mov     r12, [rbx + 0xD8]
        mov     r13, [rbx + 0xE0]
        mov     r14, [rbx + 0xE8]
        mov     r15, [rbx + 0xF0]
        mov     rsp, rax
        pop     rbx
        pop     rax
        popfq
        ret

; VOID W32LeaveStack(ULONG NewStack, PVOID Func, ULONG Arg): Func(Arg) (System V) on NewStack
; (32-bit arguments: the upper halves of their registers are undefined)
W32LeaveStack:
        mov     esp, edi
        and     rsp, -16
        xor     ebp, ebp
        mov     edi, edx
        call    rsi
.dead:  hlt
        jmp     .dead

; BOOL W32CallDllMain(PVOID Entry, PVOID Inst, ULONG Reason, PVOID Reserved)
W32CallDllMain:
        push    rbp
        mov     rbp, rsp
        push    rbx
        push    r12
        mov     rax, rdi
        mov     r8, rcx
        mov     rcx, rsi
        and     rsp, -16
        sub     rsp, 32
        call    rax
        lea     rsp, [rbp - 16]
        pop     r12
        pop     rbx
        pop     rbp
        ret

; DWORD W32CallHandler(PVOID Handler, PEXCEPTION_RECORD, PVOID Frame, PCONTEXT, PVOID DispatcherContext):
; a language-specific handler: Handler(Record, EstablisherFrame, Context, DispatcherContext)
W32CallHandler:
        push    rbp
        mov     rbp, rsp
        push    rbx
        push    r12
        mov     rax, rdi
        mov     r9, r8
        mov     r8, rcx
        mov     rcx, rsi
        and     rsp, -16
        sub     rsp, 32
        call    rax
        lea     rsp, [rbp - 16]
        pop     r12
        pop     rbx
        pop     rbp
        ret

; ---------------------------------------------------------------------------
;  exceptions (w64seh.c): capturing the caller's registers, and calling the
;  program's handlers, filters and funclets the Microsoft way
; ---------------------------------------------------------------------------
global W64CaptureContext
global W64CallFunclet
global W64CallThis
global W64CallThis2
global W64CallFilter
global W64CallTermination
global W64CallConsolidate
global ntdll_RtlCaptureContext
global kernel32_RtlCaptureContext
global kernel32_RaiseException
global ntdll_RtlRaiseException
global msvcrt__CxxThrowException
global ntdll_RtlUnwindEx
global kernel32_RtlUnwindEx
global ntdll_RtlUnwind
global kernel32_RtlUnwind
global ntdll_RtlRestoreContext
global kernel32_RtlRestoreContext
extern W64RaiseException
extern W64RaiseRecord
extern W64CxxThrow
extern W64UnwindEx

; the caller's registers into a CONTEXT on this function's own stack (left in R11); the
; caller sees RIP = the return address and RSP as after the return
%macro ENTER_CAPTURE 0
        push    rbp
        mov     rbp, rsp
        sub     rsp, 0x500
        and     rsp, -16
        mov     r11, rsp
        mov     [r11 + 0x78], rax
        mov     [r11 + 0x80], rcx
        mov     [r11 + 0x88], rdx
        mov     [r11 + 0x90], rbx
        lea     rax, [rbp + 16]
        mov     [r11 + 0x98], rax
        mov     rax, [rbp]
        mov     [r11 + 0xA0], rax
        mov     [r11 + 0xA8], rsi
        mov     [r11 + 0xB0], rdi
        mov     [r11 + 0xB8], r8
        mov     [r11 + 0xC0], r9
        mov     [r11 + 0xC8], r10
        mov     qword [r11 + 0xD0], 0
        mov     [r11 + 0xD8], r12
        mov     [r11 + 0xE0], r13
        mov     [r11 + 0xE8], r14
        mov     [r11 + 0xF0], r15
        mov     rax, [rbp + 8]
        mov     [r11 + 0xF8], rax
        pushfq
        pop     rax
        mov     [r11 + 0x44], eax
        mov     dword [r11 + 0x30], 0x0010001F
        mov     word [r11 + 0x38], 0x33
        mov     word [r11 + 0x3A], 0x2B
        mov     word [r11 + 0x3C], 0x2B
        mov     word [r11 + 0x3E], 0x53
        mov     word [r11 + 0x40], 0x2B
        mov     word [r11 + 0x42], 0x2B
        fxsave64 [r11 + 0x100]
        stmxcsr [r11 + 0x34]
        mov     rax, [r11 + 0x78]
%endmacro

; VOID RtlCaptureContext(PCONTEXT) (Win64: RCX)
ntdll_RtlCaptureContext:
kernel32_RtlCaptureContext:
        pushfq
        mov     [rcx + 0x78], rax
        mov     [rcx + 0x80], rcx
        mov     [rcx + 0x88], rdx
        mov     [rcx + 0x90], rbx
        lea     rax, [rsp + 16]
        mov     [rcx + 0x98], rax
        mov     [rcx + 0xA0], rbp
        mov     [rcx + 0xA8], rsi
        mov     [rcx + 0xB0], rdi
        mov     [rcx + 0xB8], r8
        mov     [rcx + 0xC0], r9
        mov     [rcx + 0xC8], r10
        mov     [rcx + 0xD0], r11
        mov     [rcx + 0xD8], r12
        mov     [rcx + 0xE0], r13
        mov     [rcx + 0xE8], r14
        mov     [rcx + 0xF0], r15
        mov     rax, [rsp + 8]
        mov     [rcx + 0xF8], rax
        pop     rax
        mov     [rcx + 0x44], eax
        mov     dword [rcx + 0x30], 0x0010001F
        mov     word [rcx + 0x38], 0x33
        mov     word [rcx + 0x3A], 0x2B
        mov     word [rcx + 0x3C], 0x2B
        mov     word [rcx + 0x3E], 0x53
        mov     word [rcx + 0x40], 0x2B
        mov     word [rcx + 0x42], 0x2B
        fxsave64 [rcx + 0x100]
        stmxcsr [rcx + 0x34]
        mov     rax, [rcx + 0x78]
        ret

; VOID W64CaptureContext(PCONTEXT) (System V: RDI)
W64CaptureContext:
        mov     rcx, rdi
        jmp     ntdll_RtlCaptureContext

; VOID RaiseException(DWORD Code, DWORD Flags, DWORD Count, const ULONG_PTR *Args)
kernel32_RaiseException:
        ENTER_CAPTURE
        mov     rdi, rcx
        mov     rsi, rdx
        mov     rdx, r8
        mov     rcx, r9
        mov     r8, r11
        call    W64RaiseException
        ud2

; VOID RtlRaiseException(PEXCEPTION_RECORD)
ntdll_RtlRaiseException:
        ENTER_CAPTURE
        mov     rdi, rcx
        mov     rsi, r11
        call    W64RaiseRecord
        ud2

; VOID _CxxThrowException(PVOID Object, ThrowInfo *)
msvcrt__CxxThrowException:
        ENTER_CAPTURE
        mov     rdi, rcx
        mov     rsi, rdx
        mov     rdx, r11
        call    W64CxxThrow
        ud2

; VOID RtlUnwindEx(PVOID TargetFrame, PVOID TargetIp, PEXCEPTION_RECORD, PVOID ReturnValue, PCONTEXT, PVOID History)
; VOID RtlUnwind(PVOID TargetFrame, PVOID TargetIp, PEXCEPTION_RECORD, PVOID ReturnValue)
ntdll_RtlUnwindEx:
kernel32_RtlUnwindEx:
ntdll_RtlUnwind:
kernel32_RtlUnwind:
        ENTER_CAPTURE
        mov     rdi, rcx
        mov     rsi, rdx
        mov     rdx, r8
        mov     rcx, r9
        mov     r8, r11
        call    W64UnwindEx
        ud2

; VOID RtlRestoreContext(PCONTEXT, PEXCEPTION_RECORD)
ntdll_RtlRestoreContext:
kernel32_RtlRestoreContext:
        mov     rdi, rcx
        jmp     W32Continue

; calls into the program (Microsoft x64 convention), from System V code
%macro CALL_MS 0
        push    rbp
        mov     rbp, rsp
        and     rsp, -16
        sub     rsp, 32
%endmacro
%macro RET_MS 0
        mov     rsp, rbp
        pop     rbp
        ret
%endmacro

; ULONG_PTR W64CallFunclet(PVOID Funclet, ULONG_PTR EstablisherFrame): Funclet(0, Frame)
W64CallFunclet:
        CALL_MS
        mov     rax, rdi
        xor     ecx, ecx
        mov     rdx, rsi
        call    rax
        RET_MS

; VOID W64CallThis(PVOID Fn, PVOID This)
W64CallThis:
        CALL_MS
        mov     rax, rdi
        mov     rcx, rsi
        call    rax
        RET_MS

; VOID W64CallThis2(PVOID Fn, PVOID This, PVOID Arg, ULONG_PTR Arg2)
W64CallThis2:
        CALL_MS
        mov     rax, rdi
        mov     r8, rcx
        mov     rcx, rsi
        call    rax
        RET_MS

; LONG W64CallFilter(PVOID Filter, PEXCEPTION_POINTERS, ULONG_PTR Frame)
W64CallFilter:
        CALL_MS
        mov     rax, rdi
        mov     rcx, rsi
        call    rax
        RET_MS

; VOID W64CallTermination(PVOID Handler, ULONG_PTR Abnormal, ULONG_PTR Frame)
W64CallTermination:
        CALL_MS
        mov     rax, rdi
        mov     rcx, rsi
        call    rax
        RET_MS

; PVOID W64CallConsolidate(PVOID Callback, PEXCEPTION_RECORD)
W64CallConsolidate:
        CALL_MS
        mov     rax, rdi
        mov     rcx, rsi
        call    rax
        RET_MS
