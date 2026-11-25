; ---------------------------------------------------------------------------
;  msvcrt.asm - the parts of msvcrt that are register and stack work
;
;  _except_handler3   the frame handler Visual C++ uses for __try/__except/__finally
;  _local_unwind2     runs a frame's __finally blocks down to a try level
;  _global_unwind2    unwinds the frames above one (RtlUnwind)
;  _setjmp/_setjmp3/longjmp
;  _EH_prolog        the frame setup of Visual C++ 6 functions with C++ exception handling
;  _chkstk/_alloca_probe
;  _ftol/_ftol2       a double on the FPU stack to an integer, truncated
;  _CIsin and friends math with the operands on the FPU stack
; ---------------------------------------------------------------------------
bits 32
section .text

extern kernel32_RtlUnwind
extern CrtCI1
extern CrtCI2

global msvcrt__except_handler3
global msvcrt__except_handler4_common
global msvcrt__local_unwind4
global msvcrt__except_handler2
global msvcrt__local_unwind2
global msvcrt__global_unwind2
global msvcrt__abnormal_termination
global msvcrt__setjmp
global msvcrt__EH_prolog
global msvcrt__setjmp3
global msvcrt_longjmp
global msvcrt__chkstk
global msvcrt__alloca_probe
global msvcrt__ftol
global msvcrt__ftol2
global msvcrt__ftol2_sse
global msvcrt__CIsin
global msvcrt__CIcos
global msvcrt__CItan
global msvcrt__CIsqrt
global msvcrt__CIexp
global msvcrt__CIlog
global msvcrt__CIlog10
global msvcrt__CIasin
global msvcrt__CIacos
global msvcrt__CIatan
global msvcrt__CIsinh
global msvcrt__CIcosh
global msvcrt__CItanh
global msvcrt__CIpow
global msvcrt__CIatan2
global msvcrt__CIfmod

; the registration record of a Visual C++ frame (ebp - 0x10):
;   +0 next, +4 handler, +8 scope table, +0C try level; ebp = record + 0x10
;   ebp - 0x14: the exception pointers, ebp - 0x18: the saved esp
; a scope table entry: previous try level, filter (NULL for __finally), handler

; int _except_handler3(EXCEPTION_RECORD *rec, REGISTRATION *frame, CONTEXT *ctx, void *dc)
msvcrt__except_handler2:
msvcrt__except_handler3:
        push    ebp
        mov     ebp, esp
        sub     esp, 8                  ; [ebp-8]: EXCEPTION_POINTERS
        push    ebx
        push    esi
        push    edi
        mov     eax, [ebp + 8]          ; rec
        test    dword [eax + 4], 6      ; unwinding?
        jnz     .unwind
        mov     [ebp - 8], eax
        mov     eax, [ebp + 16]
        mov     [ebp - 4], eax
        mov     ebx, [ebp + 12]         ; the frame
        lea     eax, [ebp - 8]
        mov     [ebx - 4], eax          ; the frame's exception pointers
        mov     esi, [ebx + 12]         ; try level
.next:
        cmp     esi, -1
        je      .search
        mov     edi, [ebx + 8]          ; scope table
        lea     ecx, [esi + esi * 2]
        lea     edi, [edi + ecx * 4]    ; the entry
        mov     eax, [edi + 4]          ; filter
        test    eax, eax
        jz      .outer                  ; a __finally: skip while searching
        push    ebp
        lea     ebp, [ebx + 16]         ; the function's ebp
        call    eax
        pop     ebp
        test    eax, eax
        js      .continue               ; EXCEPTION_CONTINUE_EXECUTION
        jz      .outer                  ; EXCEPTION_CONTINUE_SEARCH
        ; EXCEPTION_EXECUTE_HANDLER: unwind everything above, then this frame's inner levels
        push    0
        push    dword [ebp + 8]
        push    0
        push    ebx
        call    kernel32_RtlUnwind      ; stdcall
        push    esi
        push    ebx
        call    msvcrt__local_unwind2
        add     esp, 8
        mov     eax, [edi]              ; the entry's previous level
        mov     [ebx + 12], eax
        mov     eax, [edi + 8]          ; the handler
        lea     ebp, [ebx + 16]
        mov     dword [ebx - 4], 0
        jmp     eax                     ; it puts esp back itself
.outer:
        mov     esi, [edi]
        jmp     .next
.continue:
        xor     eax, eax                ; ExceptionContinueExecution
        jmp     .done
.unwind:
        mov     ebx, [ebp + 12]
        push    -1
        push    ebx
        call    msvcrt__local_unwind2
        add     esp, 8
.search:
        mov     eax, 1                  ; ExceptionContinueSearch
.done:
        pop     edi
        pop     esi
        pop     ebx
        mov     esp, ebp
        pop     ebp
        ret

;
; Visual C++ 2005 and later (/GS): the EH4 frame. Like EH3, but the scope table is XORed
; with the security cookie and starts with four GS words (16 bytes), and the outermost try
; level is -2. VS2015+ programs carry a small _except_handler4 that calls this one in
; vcruntime140.dll.
;
; int _except_handler4_common(UINT *cookie, void *check, EXCEPTION_RECORD *rec,
;                             REGISTRATION *frame, CONTEXT *ctx, void *dc)       (cdecl)
msvcrt__except_handler4_common:
        push    ebp
        mov     ebp, esp
        sub     esp, 12                 ; [ebp-4]: the scope records; [ebp-12]: EXCEPTION_POINTERS
        push    ebx
        push    esi
        push    edi
        mov     ebx, [ebp + 20]         ; the frame
        mov     eax, [ebx + 8]
        mov     ecx, [ebp + 8]
        xor     eax, [ecx]              ; decode the scope table
        add     eax, 16                 ; past the GS cookie offsets
        mov     [ebp - 4], eax
        mov     eax, [ebp + 16]         ; rec
        test    dword [eax + 4], 6      ; unwinding?
        jnz     .unwind4
        mov     [ebp - 12], eax
        mov     eax, [ebp + 24]
        mov     [ebp - 8], eax
        lea     eax, [ebp - 12]
        mov     [ebx - 4], eax          ; the frame's exception pointers
        mov     esi, [ebx + 12]         ; try level
.next4:
        cmp     esi, -2
        je      .search4
        mov     edi, [ebp - 4]
        lea     ecx, [esi + esi * 2]
        lea     edi, [edi + ecx * 4]    ; the entry
        mov     eax, [edi + 4]          ; filter
        test    eax, eax
        jz      .outer4
        push    ebp
        lea     ebp, [ebx + 16]
        call    eax
        pop     ebp
        test    eax, eax
        js      .continue4
        jz      .outer4
        ; EXCEPTION_EXECUTE_HANDLER
        push    0
        push    dword [ebp + 16]
        push    0
        push    ebx
        call    kernel32_RtlUnwind      ; stdcall
        push    esi
        push    ebx
        push    dword [ebp - 4]
        call    eh4_local_unwind
        add     esp, 12
        mov     eax, [edi]
        mov     [ebx + 12], eax
        mov     eax, [edi + 8]          ; the __except block
        lea     ebp, [ebx + 16]
        jmp     eax                     ; it puts esp back itself ([ebp-0x18])
.outer4:
        mov     esi, [edi]
        jmp     .next4
.continue4:
        xor     eax, eax
        jmp     .done4
.unwind4:
        push    -2
        push    ebx
        push    dword [ebp - 4]
        call    eh4_local_unwind
        add     esp, 12
.search4:
        mov     eax, 1
.done4:
        pop     edi
        pop     esi
        pop     ebx
        mov     esp, ebp
        pop     ebp
        ret

; void eh4_local_unwind(records, REGISTRATION *frame, int stop): the __finally blocks above stop
eh4_local_unwind:
        push    ebp
        mov     ebp, esp
        push    ebx
        push    esi
        push    edi
        mov     ebx, [ebp + 12]
.loop4:
        mov     esi, [ebx + 12]
        cmp     esi, -2
        je      .out4
        cmp     esi, [ebp + 16]
        je      .out4
        mov     edi, [ebp + 8]
        lea     ecx, [esi + esi * 2]
        lea     edi, [edi + ecx * 4]
        mov     eax, [edi]
        mov     [ebx + 12], eax
        cmp     dword [edi + 4], 0
        jne     .loop4
        mov     eax, [edi + 8]
        push    ebp
        lea     ebp, [ebx + 16]
        call    eax
        pop     ebp
        jmp     .loop4
.out4:
        pop     edi
        pop     esi
        pop     ebx
        pop     ebp
        ret

; void _local_unwind4(UINT *cookie, REGISTRATION *frame, int stop)
msvcrt__local_unwind4:
        mov     eax, [esp + 8]
        mov     eax, [eax + 8]
        mov     ecx, [esp + 4]
        xor     eax, [ecx]
        add     eax, 16
        push    dword [esp + 12]
        push    dword [esp + 12]
        push    eax
        call    eh4_local_unwind
        add     esp, 12
        ret

; void _local_unwind2(REGISTRATION *frame, int stop): the __finally blocks above level stop
msvcrt__local_unwind2:
        push    ebp
        mov     ebp, esp
        push    ebx
        push    esi
        push    edi
        mov     ebx, [ebp + 8]
.loop:
        mov     esi, [ebx + 12]
        cmp     esi, -1
        je      .out
        cmp     esi, [ebp + 12]
        je      .out
        mov     edi, [ebx + 8]
        lea     ecx, [esi + esi * 2]
        lea     edi, [edi + ecx * 4]
        mov     eax, [edi]
        mov     [ebx + 12], eax         ; down one level first
        cmp     dword [edi + 4], 0
        jne     .loop                   ; an __except: nothing to run
        mov     eax, [edi + 8]
        push    ebp
        lea     ebp, [ebx + 16]
        call    eax                     ; the __finally block
        pop     ebp
        jmp     .loop
.out:
        pop     edi
        pop     esi
        pop     ebx
        pop     ebp
        ret

; void _global_unwind2(REGISTRATION *frame)
msvcrt__global_unwind2:
        push    ebp
        mov     ebp, esp
        push    0
        push    0
        push    0
        push    dword [ebp + 8]
        call    kernel32_RtlUnwind
        pop     ebp
        ret

msvcrt__abnormal_termination:
        xor     eax, eax
        ret

; jmp_buf: ebp, ebx, edi, esi, esp, eip, registration, try level, cookie, unwind func, data
; _EH_prolog: eax = the function's frame handler. Pushes a C++ registration record
; (-1 state, handler, next = fs:0) under the return address, links it in, and makes
; ebp point at it + 0x0C, where the caller's ebp is kept, as Visual C++ 6 code expects
msvcrt__EH_prolog:
        push    -1
        push    eax
        mov     eax, [fs:0]
        push    eax
        mov     eax, [esp + 12]
        mov     [fs:0], esp
        mov     [esp + 12], ebp
        lea     ebp, [esp + 12]
        push    eax
        ret

msvcrt__setjmp3:
msvcrt__setjmp:
        mov     edx, [esp + 4]
        mov     [edx], ebp
        mov     [edx + 4], ebx
        mov     [edx + 8], edi
        mov     [edx + 12], esi
        lea     eax, [esp + 4]
        mov     [edx + 16], eax         ; esp after the return
        mov     eax, [esp]
        mov     [edx + 20], eax         ; eip
        mov     eax, [fs:0]
        mov     [edx + 24], eax
        mov     dword [edx + 28], -1
        mov     dword [edx + 32], 0x56433230    ; "VC20"
        mov     dword [edx + 36], 0
        xor     eax, eax
        ret

; void longjmp(jmp_buf b, int v)
msvcrt_longjmp:
        mov     ebx, [esp + 4]          ; the buffer
        mov     eax, [ebx + 24]
        cmp     eax, [fs:0]
        je      .restore
        ; the __finally blocks and handlers in between run first
        push    0
        push    0
        push    0
        push    eax
        call    kernel32_RtlUnwind
.restore:
        mov     edx, [esp + 4]
        mov     eax, [esp + 8]
        test    eax, eax
        jnz     .nz
        inc     eax
.nz:
        mov     ebp, [edx]
        mov     ebx, [edx + 4]
        mov     edi, [edx + 8]
        mov     esi, [edx + 12]
        mov     esp, [edx + 16]
        jmp     dword [edx + 20]

; _chkstk: eax bytes of stack, touched a page at a time
msvcrt__alloca_probe:
msvcrt__chkstk:
        push    ecx
        lea     ecx, [esp + 8]
        cmp     eax, 0x1000
        jb      .last
.probe:
        sub     ecx, 0x1000
        sub     eax, 0x1000
        test    [ecx], eax
        cmp     eax, 0x1000
        jae     .probe
.last:
        sub     ecx, eax
        mov     eax, esp
        test    [ecx], eax
        mov     esp, ecx
        mov     ecx, [eax]
        mov     eax, [eax + 4]
        push    eax
        ret

; edx:eax = (long long) st(0), truncated
msvcrt__ftol:
msvcrt__ftol2:
msvcrt__ftol2_sse:
        push    ebp
        mov     ebp, esp
        sub     esp, 12
        fnstcw  [ebp - 2]
        mov     ax, [ebp - 2]
        or      ax, 0x0C00
        mov     [ebp - 4], ax
        fldcw   [ebp - 4]
        fistp   qword [ebp - 12]
        fldcw   [ebp - 2]
        mov     eax, [ebp - 12]
        mov     edx, [ebp - 8]
        leave
        ret

%macro CI1 2
%1:
        sub     esp, 12
        fstp    qword [esp + 4]
        mov     dword [esp], %2
        call    CrtCI1
        add     esp, 12
        ret
%endmacro
%macro CI2 2
%1:
        sub     esp, 20
        fstp    qword [esp + 12]        ; the second operand was on top
        fstp    qword [esp + 4]
        mov     dword [esp], %2
        call    CrtCI2
        add     esp, 20
        ret
%endmacro
CI1 msvcrt__CIsin, 0
CI1 msvcrt__CIcos, 1
CI1 msvcrt__CItan, 2
CI1 msvcrt__CIsqrt, 3
CI1 msvcrt__CIexp, 4
CI1 msvcrt__CIlog, 5
CI1 msvcrt__CIlog10, 6
CI1 msvcrt__CIasin, 7
CI1 msvcrt__CIacos, 8
CI1 msvcrt__CIatan, 9
CI1 msvcrt__CIsinh, 10
CI1 msvcrt__CIcosh, 11
CI1 msvcrt__CItanh, 12
CI2 msvcrt__CIpow, 0
CI2 msvcrt__CIatan2, 1
CI2 msvcrt__CIfmod, 2

; ---------------------------------------------------------------------------
;  C++ exceptions: the frame handler's entry (eax = the function's FuncInfo) and the
;  calls into a function's catch blocks and destructor funclets with its ebp
; ---------------------------------------------------------------------------
extern CxxFrameHandler
global msvcrt___CxxFrameHandler
global msvcrt___CxxFrameHandler2
global msvcrt___CxxFrameHandler3
global CxxCallWithEbp
global CxxJump
global CxxCallThis
global CxxCallThis1
global CxxCallThis2

msvcrt___CxxFrameHandler:
msvcrt___CxxFrameHandler2:
msvcrt___CxxFrameHandler3:
        push    ebp
        mov     ebp, esp
        push    eax                     ; the FuncInfo
        push    dword [ebp + 20]
        push    dword [ebp + 16]
        push    dword [ebp + 12]
        push    dword [ebp + 8]
        call    CxxFrameHandler
        add     esp, 20
        pop     ebp
        ret

; PVOID CxxCallWithEbp(PVOID fn, ULONG ebp): fn() with that ebp; its eax back
CxxCallWithEbp:
        push    ebp
        push    ebx
        push    esi
        push    edi
        mov     eax, [esp + 20]
        mov     ebp, [esp + 24]
        call    eax
        pop     edi
        pop     esi
        pop     ebx
        pop     ebp
        ret

; CxxJump(PVOID target, ULONG ebp, ULONG esp): never returns
CxxJump:
        mov     eax, [esp + 4]
        mov     ecx, [esp + 8]
        mov     edx, [esp + 12]
        mov     ebp, ecx
        mov     esp, edx
        jmp     eax

; thiscall helpers: CxxCallThis(fn, this), CxxCallThis1(fn, this, a), CxxCallThis2(fn, this, a, b)
CxxCallThis:
        push    ebp
        mov     ebp, esp
        mov     ecx, [ebp + 12]
        call    [ebp + 8]
        mov     esp, ebp
        pop     ebp
        ret
CxxCallThis1:
        push    ebp
        mov     ebp, esp
        push    dword [ebp + 16]
        mov     ecx, [ebp + 12]
        call    [ebp + 8]
        mov     esp, ebp
        pop     ebp
        ret
CxxCallThis2:
        push    ebp
        mov     ebp, esp
        push    dword [ebp + 20]
        push    dword [ebp + 16]
        mov     ecx, [ebp + 12]
        call    [ebp + 8]
        mov     esp, ebp
        pop     ebp
        ret
