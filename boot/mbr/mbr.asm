; ---------------------------------------------------------------------------
;  ApexOS master boot record
;
;  Written to sector 0 of the hard disk by Setup, in front of the partition
;  table. The BIOS loads it at 0000:7C00; it moves itself out of the way to
;  0000:0600, reads the boot manager (APXLDR) from the sectors that follow
;  (the "boot area" before the first partition) to 0000:7C00 and jumps to it
;  with DL still holding the BIOS drive number.
;
;  Setup patches the sector count in the disk address packet that follows
;  the 'APXMBR' signature.
;
;  Built with -DHYBRID it is the MBR of the ApexOS ISO itself (its first 512
;  bytes, which a CD never reads), so the ISO also starts from a USB drive it
;  was written to: mkiso.py patches the packet with the sectors of APXLDR in the
;  image and adds a partition table; EBX = 'APXH' tells APXLDR about it.
; ---------------------------------------------------------------------------
bits 16
org 0x0600

start:
        cli
        xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     ss, ax
        mov     sp, 0x7C00
        cld
        mov     si, 0x7C00              ; move to 0000:0600
        mov     di, 0x0600
        mov     cx, 256
        rep     movsw
        jmp     0x0000:relocated

relocated:
        sti
        mov     [drive], dl
        mov     byte [tries], 3
.read:
        mov     si, dap
        mov     ah, 0x42                ; extended read (LBA)
        mov     dl, [drive]
        int     0x13
        jnc     .ok
        xor     ax, ax                  ; reset and retry
        mov     dl, [drive]
        int     0x13
        dec     byte [tries]
        jnz     .read
        mov     si, msg_err
        jmp     fail
.ok:
        cmp     word [0x7C00], 0        ; something was read?
        je      .bad
        mov     dl, [drive]
%ifdef HYBRID
        mov     ebx, 'APXH'
%endif
        jmp     0x0000:0x7C00
.bad:
        mov     si, msg_missing

fail:
        lodsb
        test    al, al
        jz      .hang
        mov     ah, 0x0E
        mov     bx, 0x0007
        int     0x10
        jmp     fail
.hang:
        cli
        hlt
        jmp     .hang

drive:          db 0
tries:          db 0
msg_err:        db "ApexOS: the boot manager could not be read from this disk.", 0
msg_missing:    db "ApexOS: the boot manager is missing. Run Setup from the ApexOS disc.", 0

align 4
%ifdef HYBRID
                db 'APXHYB', 0, 0
%else
                db 'APXMBR', 0, 0
%endif
dap:            db 0x10, 0
dap_count:      dw 16                   ; patched by Setup
                dw 0x7C00, 0x0000       ; -> 0000:7C00
                dd 1, 0                 ; from LBA 1

                times 440 - ($ - $$) db 0
