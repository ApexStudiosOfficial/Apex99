; ---------------------------------------------------------------------------
;  tramp.asm - the last steps of the UEFI boot manager, run from physical 0x5000 after it left
;  boot services: from the firmware's mode (64-bit long mode with paging, or 32-bit protected
;  mode) to plain 32-bit protected mode with flat segments and no paging, the way the BIOS
;  half of APXLDR leaves it, then on to APXLDR's efi_entry (in EDI).
;  Built with nasm into tramp.bin, which efildr.c carries as bytes (tramp.h).
;     0x5000  from x86-64 firmware (GRUBX64.EFI)
;     0x5080  from 32-bit firmware (BOOTIA32.EFI)
; ---------------------------------------------------------------------------
org 0x5000

bits 64
from64:
        cli
        lgdt    [rel gdt_desc]
        push    qword 0x08              ; into 32-bit code: compatibility mode
        lea     rax, [rel pm32]
        push    rax
        retfq

        times 0x80 - ($ - $$) db 0x90

bits 32
from32:
        cli
        lgdt    [gdt_desc]
        jmp     0x08:pm32_common

pm32:
        mov     eax, cr0                ; paging off (everything is identity-mapped)
        and     eax, 0x7FFFFFFF
        mov     cr0, eax
        mov     ecx, 0xC0000080         ; EFER: long mode off (only after a 64-bit start:
        rdmsr                           ;  a 32-bit-only processor has no EFER)
        and     eax, ~0x100
        wrmsr
pm32_common:
        mov     eax, cr0
        and     eax, 0x7FFFFFFF
        mov     cr0, eax
        mov     eax, cr4                ; no PAE, no global pages
        and     eax, ~0xA0
        mov     cr4, eax
        xor     eax, eax
        mov     cr3, eax
        mov     ax, 0x10
        mov     ds, ax
        mov     es, ax
        mov     fs, ax
        mov     gs, ax
        mov     ss, ax
        mov     esp, 0x90000
        jmp     edi

align 8
gdt:
        dq      0
        dq      0x00CF9A000000FFFF      ; 0x08 code, flat 4 GB, 32-bit
        dq      0x00CF92000000FFFF      ; 0x10 data, flat 4 GB
gdt_desc:
        dw      gdt_desc - gdt - 1
        dd      gdt
        dd      0
