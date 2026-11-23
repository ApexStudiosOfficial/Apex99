; ---------------------------------------------------------------------------
;  MTLD_F32 - ApexOS's USB loader for FAT32 drives made by Rufus in "ISO Image" mode
;  (Milestone 23)
;
;  Rufus copies the disc's files to a FAT32 drive. It knows how to make that drive
;  start for a few systems only; ApexOS takes KolibriOS's way (the disc has a
;  KOLIBRI.IMG for Rufus to see): Rufus's KolibriOS boot record loads the file
;  \HD_LOAD\USB_BOOT\MTLD_F32 to 0000:8000 with the drive's boot sector (and its
;  BPB) still at 0000:7C00 and the BIOS drive number at 0000:7A08, and runs it.
;
;  This loader then
;     - reads \BOOT\APXLDR.BIN to 0000:7C00, where the BIOS would have put it
;     - fills APXLDR's boot table in from the FAT32 drive: each boot file's first
;       sector and size (512-byte sectors; the files must be in one piece, which
;       they are on a drive Rufus just wrote)
;     - puts the start and the used size of the drive after the table, so APXLDR
;       reads all of it into memory (\APEX\RAMFAT.IMG): ApexOS runs from that copy
;       and doesn't need the USB drive (or a driver for its controller) afterwards
;     - starts APXLDR with EBX = 'APXF'
; ---------------------------------------------------------------------------

bits 16
org 0x600

%define BPB             0x7C00
%define FAT_CACHE       0x1000          ; 0000:1000, one sector of the FAT
%define DIR_SEG         0x1000          ; 1000:0000, a cluster of a folder (or 64 sectors of the FAT)
%define LDR_SEG         0x07C0

start:
        cli
        xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     ss, ax
        mov     sp, 0x7A00
        cld
        mov     si, 0x8000              ; out of the way of APXLDR, which goes to 7C00
        mov     di, 0x0600
        mov     cx, (the_end - start + 1) / 2
        rep     movsw
        jmp     0x0000:relocated
relocated:
        sti
        mov     dl, [0x7A08]
        mov     [drive], dl

        ; ---- the volume, from its BPB
        cmp     word [BPB + 0x0B], 512
        jne     bad_bpb
        mov     al, [BPB + 0x0D]
        test    al, al
        jz      bad_bpb
        mov     [spc], al
        movzx   eax, word [BPB + 0x0E]  ; reserved sectors
        add     eax, [BPB + 0x1C]       ; + hidden sectors: the FAT, on the drive
        mov     [fat_start], eax
        mov     eax, [BPB + 0x1C]
        mov     [part_start], eax
        movzx   eax, byte [BPB + 0x10]  ; FATs
        mul     dword [BPB + 0x24]      ; x sectors per FAT
        add     eax, [fat_start]
        mov     [data_start], eax
        mov     eax, [BPB + 0x24]
        mov     [fat_sectors], eax
        mov     eax, [BPB + 0x2C]
        mov     [root_cluster], eax
        movzx   eax, word [BPB + 0x13]
        test    eax, eax
        jnz     .total
        mov     eax, [BPB + 0x20]
.total: add     eax, [part_start]
        sub     eax, [data_start]
        xor     edx, edx
        movzx   ecx, byte [spc]
        div     ecx
        add     eax, 2
        mov     [cluster_end], eax      ; clusters 2 .. cluster_end-1
        movzx   eax, byte [spc]
        shl     eax, 9
        mov     [cluster_bytes], eax

        mov     si, msg_start
        call    print

        ; ---- APXLDR.BIN to 0000:7C00
        mov     si, ldr_path
        call    find_path
        jc      no_loader
        mov     [ldr_size], ecx
        cmp     ecx, 0x8000
        ja      no_loader
        mov     word [read_seg], LDR_SEG
.load:  push    eax
        call    read_cluster
        pop     eax
        call    next_cluster
        jc      .loaded
        mov     bx, [cluster_bytes]
        shr     bx, 4
        add     [read_seg], bx
        jmp     .load
.loaded:

        ; ---- its boot table
        mov     di, 0x7C00
        mov     cx, [ldr_size]
.scan:  cmp     dword [di], 'APXB'
        jne     .nx
        cmp     dword [di + 4], 'OOTT'
        jne     .nx
        cmp     dword [di + 8], 'ABLE'
        je      .table
.nx:    inc     di
        loop    .scan
        jmp     no_loader
.table: mov     [table], di
        mov     dword [di + 0x10], 9    ; 512-byte sectors
        mov     eax, [di + 0x0C]
        mov     [table_count], ax
        lea     bx, [di + 0x18]
        mov     [entry], bx
        mov     word [entry_index], 0
.entry: mov     bx, [entry]
        mov     ax, [entry_index]
        cmp     ax, [table_count]
        jae     .files_done
        cmp     dword [bx + 4], 0
        je      .files_done
        lea     si, [bx + 8]
        call    find_path
        jc      file_missing
        mov     bx, [entry]
        mov     [bx + 4], ecx           ; the size on this drive
        push    eax
        call    contiguous
        pop     eax
        jc      file_fragmented
        sub     eax, 2
        movzx   ecx, byte [spc]
        mul     ecx
        add     eax, [data_start]
        mov     bx, [entry]
        mov     [bx], eax               ; first sector
        add     word [entry], 48
        inc     word [entry_index]
        jmp     .entry
.files_done:

        ; ---- the drive's files: from the partition's start to the end of the last cluster in use
        call    last_used_cluster
        sub     eax, 1
        movzx   ecx, byte [spc]
        mul     ecx
        add     eax, [data_start]
        sub     eax, [part_start]
        cmp     eax, 0x7FFFFF
        jae     too_big
        shl     eax, 9
        mov     [used_bytes], eax
        mov     bx, [table_count]       ; after the table's entries
        imul    bx, bx, 48
        add     bx, [table]
        add     bx, 0x18
        mov     ecx, [part_start]
        mov     [bx], ecx
        mov     eax, [used_bytes]
        mov     [bx + 4], eax

        mov     dl, [drive]
        mov     ebx, 'APXF'
        jmp     0x0000:0x7C00

; ---------------------------------------------------------------------------
bad_bpb:        mov     si, msg_bpb
                jmp     fatal
no_loader:      mov     si, msg_noldr
                jmp     fatal
file_missing:   mov     si, msg_missing
                call    print
                mov     bx, [entry]
                lea     si, [bx + 8]
                jmp     fatal
file_fragmented:
                mov     si, msg_frag
                call    print
                mov     bx, [entry]
                lea     si, [bx + 8]
                jmp     fatal
too_big:        mov     si, msg_big
fatal:          call    print
                mov     si, msg_halt
                call    print
.hang:          cli
                hlt
                jmp     .hang

print:
        pusha
.next:  lodsb
        test    al, al
        jz      .done
        mov     ah, 0x0E
        mov     bx, 0x0007
        int     0x10
        jmp     .next
.done:  popa
        ret

; ---------------------------------------------------------------------------
;  read - EAX = first sector (on the drive), CX = count, ES:BX = where
; ---------------------------------------------------------------------------
read:
        push    es
        pushad
.chunk: test    cx, cx
        jz      .done
        mov     dx, cx
        cmp     dx, 64
        jbe     .n
        mov     dx, 64
.n:     mov     [dap_count], dx
        mov     [dap_off], bx
        mov     [dap_seg], es
        mov     [dap_lba], eax
        push    eax
        push    cx
        push    dx
        mov     byte [retries], 3
.try:   mov     si, dap
        mov     ah, 0x42
        mov     dl, [drive]
        int     0x13
        jnc     .ok
        xor     ax, ax
        mov     dl, [drive]
        int     0x13
        dec     byte [retries]
        jnz     .try
        mov     si, msg_read
        jmp     fatal
.ok:    pop     dx
        pop     cx
        pop     eax
        movzx   edx, dx
        add     eax, edx
        sub     cx, dx
        shl     dx, 5                   ; sectors -> paragraphs
        mov     si, es
        add     si, dx
        mov     es, si
        jmp     .chunk
.done:  popad
        pop     es
        ret

; read_cluster - cluster EAX to [read_seg]:0
read_cluster:
        push    es
        sub     eax, 2
        movzx   ecx, byte [spc]
        mul     ecx
        add     eax, [data_start]
        mov     cx, [spc]
        and     cx, 0xFF
        mov     es, [read_seg]
        xor     bx, bx
        call    read
        pop     es
        ret

; next_cluster - EAX = the cluster after EAX; CF at the end of the chain
next_cluster:
        push    es
        push    bx
        push    ecx
        push    edx
        mov     ecx, eax
        shr     eax, 7                  ; 128 entries a sector
        add     eax, [fat_start]
        cmp     eax, [fat_cached]
        je      .have
        mov     [fat_cached], eax
        push    ecx
        xor     bx, bx
        mov     es, bx
        mov     bx, FAT_CACHE
        mov     cx, 1
        call    read
        pop     ecx
.have:  and     ecx, 0x7F
        mov     eax, [FAT_CACHE + ecx * 4]
        and     eax, 0x0FFFFFFF
        cmp     eax, 2
        jb      .end
        cmp     eax, 0x0FFFFFF7
        jae     .end
        clc
        jmp     .out
.end:   stc
.out:   pop     edx
        pop     ecx
        pop     bx
        pop     es
        ret

; contiguous - is the file at cluster EAX, ECX bytes, in one piece? CF if not
contiguous:
        push    eax
        mov     eax, ecx
        xor     edx, edx
        div     dword [cluster_bytes]
        test    edx, edx
        jz      .whole
        inc     eax
.whole: mov     ecx, eax
        pop     eax
.loop:  cmp     ecx, 1
        jbe     .yes
        mov     edx, eax
        call    next_cluster
        jc      .no
        inc     edx
        cmp     eax, edx
        jne     .no
        dec     ecx
        jmp     .loop
.yes:   clc
        ret
.no:    stc
        ret

; ---------------------------------------------------------------------------
;  find_path - DS:SI = "\DIR\FILE.EXT"; EAX = first cluster, ECX = size; CF if not there
; ---------------------------------------------------------------------------
find_path:
        mov     eax, [root_cluster]
.skip:  cmp     byte [si], '\'
        jne     .part
        inc     si
        jmp     .skip
.part:  cmp     byte [si], 0
        je      .notfound
        push    eax
        mov     di, name83
        mov     cx, 11
        mov     al, ' '
        push    di
        rep     stosb
        pop     di
        mov     word [name_limit], name83 + 8
.ch:    lodsb
        cmp     al, 0
        je      .end
        cmp     al, '\'
        je      .end
        cmp     al, '.'
        jne     .notdot
        mov     di, name83 + 8
        mov     word [name_limit], name83 + 11
        jmp     .ch
.notdot:
        cmp     al, 'a'
        jb      .up
        cmp     al, 'z'
        ja      .up
        sub     al, 0x20
.up:    cmp     di, [name_limit]
        jae     .ch
        stosb
        jmp     .ch
.end:   mov     [name_end], al
        pop     eax
        push    si
        call    search_dir
        pop     si
        jc      .notfound
        cmp     byte [name_end], 0
        je      .found
        jmp     .skip
.found: clc
        ret
.notfound:
        stc
        ret

; search_dir - name83 in the folder at cluster EAX: EAX = its cluster, ECX = its size
search_dir:
        mov     [dir_cluster], eax
        mov     word [read_seg], DIR_SEG
        call    read_cluster
        push    ds
        push    es
        mov     ax, DIR_SEG
        mov     es, ax
        xor     di, di
        mov     dx, [cluster_bytes]
        shr     dx, 5
.e:     cmp     byte [es:di], 0
        je      .none
        cmp     byte [es:di], 0xE5
        je      .next
        cmp     byte [es:di + 11], 0x0F ; a long name
        je      .next
        test    byte [es:di + 11], 0x08 ; the volume label
        jnz     .next
        push    di
        mov     si, name83
        mov     cx, 11
        repe    cmpsb
        pop     di
        je      .match
.next:  add     di, 32
        dec     dx
        jnz     .e
        pop     es
        pop     ds
        mov     eax, [dir_cluster]
        call    next_cluster
        jnc     search_dir
        stc
        ret
.none:  pop     es
        pop     ds
        stc
        ret
.match: mov     ax, [es:di + 0x14]
        shl     eax, 16
        mov     ax, [es:di + 0x1A]
        mov     ecx, [es:di + 0x1C]
        pop     es
        pop     ds
        clc
        ret

; last_used_cluster - EAX = the highest cluster the FAT says is in use (at least 2)
last_used_cluster:
        push    es
        mov     dword [last_used], 2
        mov     dword [fat_done], 0
        mov     dword [fat_index], 0
.chunk: mov     eax, [fat_done]
        cmp     eax, [fat_sectors]
        jae     .out
        mov     ecx, [fat_sectors]
        sub     ecx, eax
        cmp     ecx, 64
        jbe     .n
        mov     ecx, 64
.n:     mov     [fat_chunk], cx
        add     eax, [fat_start]
        mov     bx, DIR_SEG
        mov     es, bx
        xor     bx, bx
        call    read
        movzx   ecx, word [fat_chunk]
        shl     ecx, 7                  ; entries
        xor     si, si
.ent:   mov     eax, [fat_index]
        cmp     eax, [cluster_end]
        jae     .out
        mov     eax, [es:si]
        and     eax, 0x0FFFFFFF
        jz      .free
        mov     eax, [fat_index]
        mov     [last_used], eax
.free:  add     si, 4
        inc     dword [fat_index]
        dec     ecx
        jnz     .ent
        movzx   eax, word [fat_chunk]
        add     [fat_done], eax
        jmp     .chunk
.out:   mov     eax, [last_used]
        pop     es
        ret

; ---------------------------------------------------------------------------
align 4
dap:            db 0x10, 0
dap_count:      dw 0
dap_off:        dw 0
dap_seg:        dw 0
dap_lba:        dd 0, 0
retries:        db 0
drive:          db 0
spc:            db 0, 0
align 4
part_start:     dd 0
fat_start:      dd 0
data_start:     dd 0
fat_sectors:    dd 0
root_cluster:   dd 0
cluster_end:    dd 0
cluster_bytes:  dd 0
fat_cached:     dd 0xFFFFFFFF
ldr_size:       dd 0
dir_cluster:    dd 0
last_used:      dd 0
used_bytes:     dd 0
fat_done:       dd 0
fat_index:      dd 0
name_limit:     dw 0
fat_chunk:      dw 0
read_seg:       dw 0
table:          dw 0
table_count:    dw 0
entry:          dw 0
entry_index:    dw 0
name_end:       db 0
name83:         times 11 db ' '
ldr_path:       db "\BOOT\APXLDR.BIN", 0
msg_start:      db "Starting ApexOS from the USB drive...", 13, 10, 0
msg_bpb:        db "ApexOS: this drive's FAT32 boot sector isn't the one this loader expects.", 13, 10, 0
msg_noldr:      db "ApexOS: \BOOT\APXLDR.BIN is missing on this drive.", 13, 10, 0
msg_missing:    db "ApexOS: a boot file is missing on this drive: ", 0
msg_frag:       db "ApexOS: a boot file is fragmented; write the drive again with Rufus: ", 0
msg_big:        db "ApexOS: the files on this drive take more than 4 GB.", 13, 10, 0
msg_read:       db "ApexOS: the USB drive couldn't be read.", 13, 10, 0
msg_halt:       db 13, 10, "ApexOS cannot start.", 0
the_end:
