# eh4.s - a function with an EH4 __try/__except frame, as cl /GS makes them, and the small
# _except_handler4 every VS2015+ program carries (it calls vcruntime140!_except_handler4_common).
        .intel_syntax noprefix
        .text
        .globl _eh4_test
        .globl __except_handler4
__except_handler4:
        push    ebp
        mov     ebp, esp
        push    dword ptr [ebp + 20]
        push    dword ptr [ebp + 16]
        push    dword ptr [ebp + 12]
        push    dword ptr [ebp + 8]
        mov     eax, offset _check_cookie
        push    eax
        mov     eax, offset _cookie
        push    eax
        call    dword ptr [__imp___except_handler4_common]
        add     esp, 24
        pop     ebp
        ret
_check_cookie:
        ret
_filter:                                # __except (EXCEPTION_EXECUTE_HANDLER): ebp is the function's
        mov     eax, 1
        ret
_eh4_test:
        push    ebp
        mov     ebp, esp
        push    -2                      # try level
        mov     eax, offset _scope
        xor     eax, dword ptr [_cookie]
        push    eax                     # the scope table, encoded
        mov     ecx, offset __except_handler4
        push    ecx
        push    dword ptr fs:[0]
        sub     esp, 8                  # [ebp-0x14] exception pointers, [ebp-0x18] saved esp
        push    ebx
        push    esi
        push    edi
        mov     dword ptr [ebp - 0x18], esp
        lea     eax, [ebp - 0x10]
        mov     dword ptr fs:[0], eax
        mov     dword ptr [ebp - 4], 0  # __try {
        xor     eax, eax
        mov     eax, dword ptr [eax]    #   *(int *)0
        mov     eax, 1                  #   (not reached)
        jmp     _out
_handler:                               # } __except (...) {
        mov     esp, dword ptr [ebp - 0x18]
        mov     dword ptr [ebp - 4], -2
        mov     eax, 42                 # }
_out:
        mov     ecx, dword ptr [ebp - 0x10]
        mov     dword ptr fs:[0], ecx
        pop     edi
        pop     esi
        pop     ebx
        mov     esp, ebp
        pop     ebp
        ret
        .data
        .p2align 2
_cookie:
        .long   0x3C5A9E17
_scope:
        .long   -2, 0, -0x28, 0         # GS cookie offsets (unused here)
        .long   -2, _filter, _handler   # level 0: enclosing -2, filter, handler
