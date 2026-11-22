; ---------------------------------------------------------------------------
;  trap.asm - kernel entry, interrupt/trap stubs, context switch
; ---------------------------------------------------------------------------
bits 32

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
; Called by APXLDR as KiSystemStartup(PLOADER_PARAMETER_BLOCK) with paging
; on and a temporary stack. Switch to the boot (idle thread) stack first.
KiSystemStartup:
        cli
        mov     eax, [esp + 4]
        mov     esp, KiBootStackTop
        xor     ebp, ebp
        push    eax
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
        push    dword 0                 ; no CPU error code: push a dummy
  %endif
        push    dword i
        jmp     KiCommonTrap
  %assign i i + 1
%endrep

; Builds a KTRAP_FRAME and calls KiInterruptDispatch(PKTRAP_FRAME)
KiCommonTrap:
        pushad
        push    ds
        push    es
        push    fs
        push    gs
        mov     ax, 0x10
        mov     ds, ax
        mov     es, ax
        mov     gs, ax
        mov     ax, 0x30                ; KGDT_R0_PCR
        mov     fs, ax
        cld
        push    esp
        call    KiInterruptDispatch
        add     esp, 4
        pop     gs
        pop     fs
        pop     es
        pop     ds
        popad
        add     esp, 8                  ; vector + error code
        iretd

; ------------------------------------------------------------------ context switch
; VOID KiSwapContext(ULONG *OldEspSave, ULONG NewEsp)
; Saves callee-saved registers + EFLAGS on the old stack, switches stacks.
KiSwapContext:
        mov     eax, [esp + 4]
        mov     edx, [esp + 8]
        push    ebp
        push    ebx
        push    esi
        push    edi
        pushfd
        push    gs                      ; POSIX threads keep their TLS selector in %gs
        push    fs                      ; Windows programs keep their TEB selector in %fs
        mov     [eax], esp
        mov     esp, edx
        pop     fs
        pop     gs
        popfd
        pop     edi
        pop     esi
        pop     ebx
        pop     ebp
        ret

; First code a new thread runs (its initial stack "returns" here).
KiThreadStartupThunk:
        xor     ebp, ebp
        call    KiThreadStartup
.dead:  cli
        hlt
        jmp     .dead

section .data
align 4
KiTrapStubTable:
%assign i 0
%rep 256
        dd      KiTrap %+ i
  %assign i i + 1
%endrep

section .bss
alignb 16
KiBootStack:
        resb    16384
KiBootStackTop:
