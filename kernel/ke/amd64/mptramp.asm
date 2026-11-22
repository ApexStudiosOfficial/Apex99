; mptramp.asm (x86-64) - where the other processors start (Milestone 27)
;
; As the x86 one, with one more step: real mode, protected mode, then long mode with the
; kernel's PML4 (the first 2 MB mapped one-to-one for the moment), then a jump to this page's
; kernel address KVA and KiApMain(Index) on a stack of its own.

TRAMP equ 0x6000
KVA   equ 0x80006000

bits 16
start:
    jmp near rm
    times 8 - ($ - $$) db 0
d_cr3:    dd 0                  ; +8
d_cr4:    dd 0                  ; +12
d_cr0:    dd 0                  ; +16
d_efer:   dd 0, 0               ; +20
d_index:  dd 0                  ; +28
d_stack:  dq 0                  ; +32
d_entry:  dq 0                  ; +40
d_idtr:   dw 0                  ; +48
          dq 0
          times 64 - ($ - $$) db 0
d_eoi:    dq 0                  ; +64
d_fault:  dd 0                  ; +72
d_handlers:                     ; +76
          dd KVA + h_timer, KVA + h_iret, KVA + h_fault
          times 96 - ($ - $$) db 0
gdt:      dq 0
          dq 0x00CF9A000000FFFF ; 0x08 code32
          dq 0x00CF92000000FFFF ; 0x10 data
          dq 0x00AF9A000000FFFF ; 0x18 code64
gdt_end:
gdtr_low: dw gdt_end - gdt - 1
          dd TRAMP + gdt
gdtr_kva: dw gdt_end - gdt - 1
          dq KVA + gdt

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
    mov eax, [TRAMP + d_cr4]
    mov cr4, eax                ; PAE among them
    mov eax, [TRAMP + d_cr3]
    mov cr3, eax
    mov ecx, 0xC0000080
    mov eax, [TRAMP + d_efer]
    mov edx, [TRAMP + d_efer + 4]
    wrmsr                       ; LME
    mov eax, [TRAMP + d_cr0]
    mov cr0, eax                ; paging on: long mode, still running one-to-one
    jmp 0x18:(TRAMP + lm)

bits 64
lm:
    mov rax, KVA + hi
    jmp rax
hi:
    mov rax, KVA
    lgdt [rax + gdtr_kva]
    lidt [rax + d_idtr]
    xor ecx, ecx
    mov ss, cx
    mov rsp, [rax + d_stack]
    mov edi, [rax + d_index]
    mov rbx, [rax + d_entry]
    call rbx
.halt:
    cli
    hlt
    jmp .halt

h_timer:
    push rax
    mov rax, KVA
    mov rax, [rax + d_eoi]
    test rax, rax
    jz .x2
    mov dword [rax], 0
    pop rax
    iretq
.x2:                            ; x2APIC: the EOI is an MSR (Milestone 32)
    push rcx
    push rdx
    mov ecx, 0x80B
    xor eax, eax
    xor edx, edx
    wrmsr
    pop rdx
    pop rcx
    pop rax
    iretq
h_iret:
    iretq
h_fault:
    mov rax, KVA
    mov dword [rax + d_fault], 1
.stop:
    cli
    hlt
    jmp .stop
