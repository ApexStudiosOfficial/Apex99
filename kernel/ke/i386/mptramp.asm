; mptramp.asm (x86) - where the other processors start (Milestone 27)
;
; mp.c copies this to physical TRAMP and sends each processor INIT and STARTUP with vector
; TRAMP >> 12. It starts in real mode at TRAMP, goes to protected mode with paging on (the
; kernel's page directory, with the first 4 MB mapped one-to-one for the moment), jumps to the
; same page's kernel address KVA, and calls KiApMain(Index) on a stack of its own. The handlers
; for its interrupts live here too, at their KVA addresses.
;
; Assembled as a flat binary; the data block's offsets are mp.c's TRAMP_* constants.

TRAMP equ 0x6000
KVA   equ 0x80006000

bits 16
start:
    jmp near rm
    times 8 - ($ - $$) db 0
d_cr3:    dd 0                  ; +8
d_cr4:    dd 0                  ; +12
d_cr0:    dd 0                  ; +16
d_efer:   dd 0, 0               ; +20 (x86-64 only)
d_index:  dd 0                  ; +28
d_stack:  dq 0                  ; +32
d_entry:  dq 0                  ; +40
d_idtr:   dw 0                  ; +48
          dq 0
          times 64 - ($ - $$) db 0
d_eoi:    dq 0                  ; +64 the local APIC's EOI register (kernel address)
d_fault:  dd 0                  ; +72 a processor's exception: vector + 1
d_handlers:                     ; +76 kernel addresses of the handlers, for mp.c's IDT
          dd KVA + h_timer, KVA + h_iret, KVA + h_fault
          times 96 - ($ - $$) db 0
gdt:      dq 0
          dq 0x00CF9A000000FFFF ; 0x08 code, flat
          dq 0x00CF92000000FFFF ; 0x10 data, flat
          dq 0x00AF9A000000FFFF ; 0x18 64-bit code
gdt_end:
gdtr_low: dw gdt_end - gdt - 1
          dd TRAMP + gdt
gdtr_kva: dw gdt_end - gdt - 1
          dd KVA + gdt

rm:
    cli
    mov ax, cs
    mov ds, ax
    lgdt [gdtr_low]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    jmp dword 0x08:(TRAMP + pm)

bits 32
pm:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor ax, ax
    mov fs, ax
    mov gs, ax
    mov eax, [TRAMP + d_cr4]
    mov cr4, eax
    mov eax, [TRAMP + d_cr3]
    mov cr3, eax
    mov eax, [TRAMP + d_cr0]
    mov cr0, eax                ; paging on: the next fetch still finds this page one-to-one
    jmp 0x08:(KVA + hi)
hi:
    lgdt [KVA + gdtr_kva]
    lidt [KVA + d_idtr]
    mov esp, [KVA + d_stack]
    push dword [KVA + d_index]
    mov eax, [KVA + d_entry]
    call eax
.halt:
    cli
    hlt
    jmp .halt

; the local APIC's timer: wakes the processor from HLT to look for work
h_timer:
    push eax
    mov eax, [KVA + d_eoi]
    test eax, eax
    jz .x2
    mov dword [eax], 0
    pop eax
    iretd
.x2:                            ; x2APIC: the EOI is an MSR (Milestone 32)
    push ecx
    push edx
    mov ecx, 0x80B
    xor eax, eax
    xor edx, edx
    wrmsr
    pop edx
    pop ecx
    pop eax
    iretd
h_iret:
    iretd
; an exception on a helper processor: say so and stop it (mp.c then does the work itself)
h_fault:
    mov dword [KVA + d_fault], 1
.stop:
    cli
    hlt
    jmp .stop
