; ---------------------------------------------------------------------------
;  w32entry.asm - the Win32 subsystem's stack and register work
;
;  W32RunOnStack     a thread of a Windows program starts on its own stack
;  W32ExceptionStub  where a faulting thread goes (the trap returns here): the
;                    exception is dispatched on the program's stack, below the fault
;  W32Continue       resumes a CONTEXT (an exception handler said "continue")
;  W32KillStub       where an ending program's busy threads are sent
;  W32LeaveStack     moves to the thread's kernel stack to end it (its own stack
;                    is about to be freed)
; ---------------------------------------------------------------------------
bits 32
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

; VOID W32RunOnStack(PVOID Func, PVOID Arg, PVOID StackTop): Func(Arg) as WINAPI, on that stack
W32RunOnStack:
        mov     eax, [esp + 4]
        mov     ecx, [esp + 8]
        mov     edx, [esp + 12]
        mov     esp, edx
        xor     ebp, ebp
        push    ecx
        call    eax                     ; stdcall: it pops its argument
        push    eax
        call    W32ThreadReturned
.dead:  hlt
        jmp     .dead

W32ExceptionStub:
        cld
        call    W32DispatchFault
.dead:  hlt
        jmp     .dead

W32KillStub:
        cld
        and     esp, ~15
        call    W32Killed
.dead:  hlt
        jmp     .dead

; VOID W32Continue(PCONTEXT Ctx): every integer register, EFLAGS, ESP and EIP from Ctx
;   CONTEXT offsets: Edi 9Ch, Esi A0h, Ebx A4h, Edx A8h, Ecx ACh, Eax B0h, Ebp B4h, Eip B8h,
;   EFlags C0h, Esp C4h
W32Continue:
        mov     ebx, [esp + 4]
        mov     eax, [ebx + 0xC4]       ; the stack it continues on
        sub     eax, 40
        mov     ecx, [ebx + 0x9C]
        mov     [eax + 0], ecx          ; edi
        mov     ecx, [ebx + 0xA0]
        mov     [eax + 4], ecx          ; esi
        mov     ecx, [ebx + 0xB4]
        mov     [eax + 8], ecx          ; ebp
        mov     dword [eax + 12], 0     ; (esp, skipped by popad)
        mov     ecx, [ebx + 0xA4]
        mov     [eax + 16], ecx         ; ebx
        mov     ecx, [ebx + 0xA8]
        mov     [eax + 20], ecx         ; edx
        mov     ecx, [ebx + 0xAC]
        mov     [eax + 24], ecx         ; ecx
        mov     ecx, [ebx + 0xB0]
        mov     [eax + 28], ecx         ; eax
        mov     ecx, [ebx + 0xC0]
        and     ecx, ~0x100             ; no single-stepping
        or      ecx, 0x200              ; interrupts on
        mov     [eax + 32], ecx         ; eflags
        mov     ecx, [ebx + 0xB8]
        mov     [eax + 36], ecx         ; eip
        mov     esp, eax
        popad
        popfd
        ret

; VOID W32LeaveStack(ULONG NewStack, PVOID Func, ULONG Arg): Func(Arg) (cdecl) on NewStack, no return
W32LeaveStack:
        mov     eax, [esp + 4]
        mov     ecx, [esp + 8]
        mov     edx, [esp + 12]
        mov     esp, eax
        xor     ebp, ebp
        push    edx
        call    ecx
.dead:  hlt
        jmp     .dead

; BOOL W32CallDllMain(PVOID Entry, PVOID Inst, ULONG Reason, PVOID Reserved): calls a DLL's entry
; point and copes with entry points that don't keep the stack balanced
W32CallDllMain:
        push    ebp
        mov     ebp, esp
        push    ebx
        push    esi
        push    edi
        push    dword [ebp + 20]
        push    dword [ebp + 16]
        push    dword [ebp + 12]
        call    [ebp + 8]
        lea     esp, [ebp - 12]
        pop     edi
        pop     esi
        pop     ebx
        pop     ebp
        ret

; DWORD W32CallHandler(PVOID Handler, PEXCEPTION_RECORD, PVOID Frame, PCONTEXT, PVOID DispatcherContext):
; an exception handler (cdecl), with every register it might clobber saved
W32CallHandler:
        push    ebp
        mov     ebp, esp
        push    ebx
        push    esi
        push    edi
        push    dword [ebp + 24]
        push    dword [ebp + 20]
        push    dword [ebp + 16]
        push    dword [ebp + 12]
        call    [ebp + 8]
        lea     esp, [ebp - 12]
        pop     edi
        pop     esi
        pop     ebx
        pop     ebp
        ret
