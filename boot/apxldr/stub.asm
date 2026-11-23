; ---------------------------------------------------------------------------
;  APXLDR real-mode stub  -  ApexOS Boot Manager, stage 1
;
;  Started three ways, all at 0000:7C00:
;     - from the ApexOS disc, as an El Torito "no emulation" image
;     - from a USB drive the ISO was written to (Rufus "DD image" mode or dd): the
;       ISO's first sector holds a hybrid MBR that reads us from the image and says
;       so in EBX ('APXH'); the boot table is in CD sectors then, so it is converted
;       to 512-byte ones, and the whole image is read into memory too (a module the
;       kernel turns into CdRom0: ApexOS has no USB storage driver)
;     - from a FAT32 USB drive Rufus made in "ISO Image" mode: Rufus takes the disc
;       for KolibriOS (it has KOLIBRI.IMG) and installs the boot record that starts
;       \HD_LOAD\USB_BOOT\MTLD_F32, ApexOS's USB loader (boot/usbfat), which loads us,
;       fills the boot table in from the FAT32 drive and says so in EBX ('APXF'); the
;       drive's files are read into memory too (\APEX\RAMFAT.IMG, Milestone 23)
;     - from UEFI, by ApexOS's UEFI boot manager (boot/efi), which does all of this
;       itself and starts the 32-bit half at efi_entry (Milestone 31)
;     - from the hard disk, by the ApexOS MBR (Setup copies it to the sectors
;       in front of the first partition and rewrites the boot table)
;  Like the 16-bit half of NTLDR it does everything that needs the BIOS:
;     - on the disc, offers "Press any key to boot from CD or DVD" when
;       ApexOS is already installed on the hard disk, else starts from it
;     - F8 opens the Advanced Boot Options menu
;     - enables A20 and "unreal" mode so it can copy above 1 MB
;     - reads the E820 memory map
;     - reads every boot file listed in the boot table
;     - picks and sets a VESA linear-framebuffer graphics mode
;  then switches to 32-bit protected mode and calls OslMain (osloader.c).
; ---------------------------------------------------------------------------

%define LOADER_BLOCK        0x22000
%define LB_SEG              0x2200          ; LOADER_BLOCK >> 4
%define LB_BOOTDRIVE        24
%define LB_FB               32
%define LB_MEMCOUNT         64
%define LB_BOOTOPTIONS      68
%define LB_MEMDESC          72
%define LB_MODCOUNT         1608
%define LB_BOOTMEDIA        1612
%define LB_MODULES          1616
%define LB_VMODES           3072            ; BOOT_VIDEO_MODES (Milestone 35): 'VMOD', count, EDID size, 64 modes
%define LB_SIZE             2512

%define VBE_SEG             0x2100          ; controller info at 0x21000, mode info at 0x21200
%define BOUNCE_SEG          0x1000          ; 64 KB disk bounce buffer at 0x10000
%define FILEBUF             0x01000000      ; 16 MB (Milestone 35: the kernel image may use 1-16 MB)
%define MAX_BOOT_FILES      16

bits 16
section .stub progbits alloc exec write

global _start16
extern OslMain
extern __bss_start
extern __bss_end

_start16:
        cli
        jmp     0x0000:.flat            ; normalise CS:IP (some BIOSes use 07C0:0000)
.flat:
        xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     ss, ax
        mov     sp, 0x7C00
        sti
        cld
        mov     [boot_drive], dl
        cmp     ebx, 'APXH'             ; the hybrid MBR of a USB drive
        jne     .not_usb
        call    usb_table
.not_usb:
        cmp     ebx, 'APXF'             ; MTLD_F32 on a FAT32 USB drive
        jne     .not_fat
        call    fat_table
.not_fat:

        mov     ax, 0x0003              ; clean 80x25 text screen, no cursor
        int     0x10
        mov     ah, 0x01
        mov     cx, 0x2607
        int     0x10

        ; clear the loader parameter block
        push    es
        mov     ax, LB_SEG
        mov     es, ax
        xor     di, di
        xor     ax, ax
        mov     cx, (LB_SIZE + 1) / 2
        rep     stosw
        pop     es

        mov     byte [menu_choice], 1
        cmp     byte [table_shift], 11
        jne     .not_cd
        call    offer_hard_disk         ; may chain-load the installed system
.not_cd:
        call    poll_f8                 ; a short window for F8 before loading
        cmp     byte [usb_boot], 0
        je      .quiet
        mov     si, msg_usb
        call    print
.quiet:
        call    enable_a20
        call    enter_unreal
        call    get_memory_map
        call    load_files              ; also watches for F8
        cmp     byte [want_menu], 0
        je      .no_menu
        call    advanced_menu
.no_menu:
        push    es
        mov     ax, LB_SEG
        mov     es, ax
        movzx   eax, byte [menu_choice]
        mov     [es:LB_BOOTOPTIONS], eax
        mov     eax, 1                  ; 1 = disc (or its image on a USB drive), 2 = hard disk
        cmp     byte [table_shift], 11
        je      .media
        cmp     byte [usb_boot], 0
        jne     .media
        mov     eax, 2
.media: mov     [es:LB_BOOTMEDIA], eax
        pop     es

        call    setup_video             ; no BIOS text output after this

        ; ---------------------------------------- enter protected mode
        cli
        lgdt    [gdt_desc]
        mov     eax, cr0
        or      eax, 1
        mov     cr0, eax
        jmp     dword 0x08:pm_entry

;---------------------------------------------------------------------------
;  fat_table - started by MTLD_F32: the boot table already holds the FAT32 drive's
;  512-byte sectors; the first free entry gets the drive's files (fat_lba/fat_bytes)
; ---------------------------------------------------------------------------
fat_table:
        mov     byte [usb_boot], 1
        mov     bx, boot_table_entries
        xor     cx, cx
.entry: cmp     dword [bx + 4], 0
        je      .free
        add     bx, 48
        inc     cx
        cmp     cx, MAX_BOOT_FILES
        jb      .entry
        ret
.free:  mov     eax, [fat_bytes]
        test    eax, eax
        jz      .done
        mov     [bx + 4], eax
        mov     eax, [fat_lba]
        mov     [bx], eax
        lea     di, [bx + 8]
        mov     si, ramfat_name
        mov     cx, ramfat_name_end - ramfat_name
        rep     movsb
.done:  ret

;---------------------------------------------------------------------------
;  usb_table - started from a USB drive holding the disc image: the boot table's
;  CD sectors become 512-byte ones, and the first free entry gets the whole image
; ---------------------------------------------------------------------------
usb_table:
        mov     byte [usb_boot], 1
        mov     dword [table_shift], 9
        mov     bx, boot_table_entries
        xor     cx, cx
.entry: cmp     dword [bx + 4], 0
        je      .free
        shl     dword [bx], 2
        add     bx, 48
        inc     cx
        cmp     cx, MAX_BOOT_FILES
        jb      .entry
        ret
.free:  mov     eax, [image_sectors]
        test    eax, eax
        jz      .done
        shl     eax, 11
        mov     dword [bx], 0
        mov     [bx + 4], eax
        lea     di, [bx + 8]
        mov     si, ramcd_name
        mov     cx, ramcd_name_end - ramcd_name
        rep     movsb
.done:  ret

; ---------------------------------------------------------------------------
;  print  - DS:SI zero-terminated string via BIOS teletype
; ---------------------------------------------------------------------------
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

fatal:                                  ; SI = message
        call    print
        mov     si, msg_halt
        call    print
.hang:  cli
        hlt
        jmp     .hang

; ---------------------------------------------------------------------------
;  poll_key - non-blocking: AH = scan, AL = ascii, ZF set when no key.
;  An F8 (or 8) remembers that the Advanced Boot Options menu was asked for.
; ---------------------------------------------------------------------------
poll_key:
        mov     ah, 0x01
        int     0x16
        jz      .none
        mov     ah, 0x00
        int     0x16
        cmp     ah, 0x42                ; F8
        jne     .notf8
        mov     byte [want_menu], 1
.notf8:
        or      ah, ah                  ; clear ZF (scan codes are never 0 for real keys)
        jnz     .ret
        or      al, 1
.ret:   ret
.none:  xor     ax, ax                  ; ZF = 1
        ret

; wait about one second for F8, quietly
poll_f8:
        mov     eax, [0x46C]
        mov     [menu_start], eax
.loop:  call    poll_key
        mov     eax, [0x46C]
        sub     eax, [menu_start]
        cmp     eax, 18
        jb      .loop
        ret

; ---------------------------------------------------------------------------
;  offer_hard_disk - booted from the disc: if ApexOS is installed on the
;  first hard disk, wait 5 s for a key ("boot from CD"), else start the disk.
; ---------------------------------------------------------------------------
offer_hard_disk:
        mov     dword [dap_lba], 0
        mov     word [dap_count], 1
        mov     word [dap_off], 0
        mov     word [dap_seg], BOUNCE_SEG
        mov     si, dap
        mov     ah, 0x42
        mov     dl, 0x80
        int     0x13
        jc      .no
        push    ds
        mov     ax, BOUNCE_SEG
        mov     ds, ax
        cmp     word [510], 0xAA55
        jne     .no_ds
        xor     bx, bx                  ; look for the ApexOS MBR signature
.scan:  cmp     dword [bx], 'APXM'
        jne     .nx
        cmp     word [bx + 4], 'BR'
        je      .found
.nx:    inc     bx
        cmp     bx, 440
        jb      .scan
.no_ds: pop     ds
.no:    ret
.found: pop     ds
        mov     si, msg_presskey
        call    print
        mov     eax, [0x46C]
        mov     [menu_start], eax
        mov     byte [dots], 0
.wait:  call    poll_key
        jnz     .from_cd                ; any key: start from the disc
        mov     eax, [0x46C]
        sub     eax, [menu_start]
        cmp     eax, 91                 ; ~5 seconds
        jae     .chain
        xor     edx, edx
        mov     ecx, 9
        div     ecx
        cmp     al, [dots]
        jbe     .wait
        mov     [dots], al
        mov     si, msg_dot
        call    print
        jmp     .wait
.from_cd:
        mov     ax, 0x0003
        int     0x10
        mov     ah, 0x01
        mov     cx, 0x2607
        int     0x10
        ret
.chain:
        ; copy the MBR to 0000:7C00 (where we are running) from a little
        ; trampoline at 0000:0500, then jump to it as the BIOS would
        mov     ax, 0x0003
        int     0x10
        cli
        xor     ax, ax
        mov     es, ax
        mov     di, 0x0500
        mov     si, trampoline
        mov     cx, trampoline_end - trampoline
        rep     movsb
        mov     ax, BOUNCE_SEG
        mov     ds, ax
        xor     si, si
        xor     ax, ax
        mov     es, ax
        mov     di, 0x7C00
        mov     cx, 256
        jmp     0x0000:0x0500

trampoline:
        rep     movsw
        xor     ax, ax
        mov     ds, ax
        mov     ss, ax
        mov     sp, 0x7C00
        mov     dl, 0x80
        sti
        jmp     0x0000:0x7C00
trampoline_end:

; ---------------------------------------------------------------------------
;  advanced_menu - the F8 menu, highlighted with the arrow keys like Windows'.
;  Sets menu_choice: 1 normal, 2 safe mode, 3 no sound, 4 no disks,
;  5 no mouse integration, 7 simulated Wi-Fi, 8 boot messages (6, the file
;  system self-test, is a hidden key 9).
; ---------------------------------------------------------------------------
advanced_menu:
        mov     ax, 0x0003
        int     0x10
        mov     ah, 0x01
        mov     cx, 0x2607
        int     0x10
        mov     byte [menu_sel], 6      ; "Start ApexOS normally"
.draw:
        mov     dh, 1
        mov     dl, 25
        mov     si, msg_adv_title
        mov     bl, 0x07
        call    print_at
        mov     dh, 3
        mov     dl, 1
        mov     si, msg_adv_for
        call    print_at
        mov     dh, 4
        mov     si, msg_adv_help
        call    print_at
        xor     cx, cx
.item:  mov     bx, cx
        shl     bx, 1
        mov     si, [menu_items + bx]
        mov     dh, 6
        add     dh, cl
        cmp     cl, 6
        jne     .row
        inc     dh                      ; a gap before "normally"
.row:   mov     dl, 4
        mov     bl, 0x07
        cmp     cl, [menu_sel]
        jne     .attr
        mov     bl, 0x70
.attr:  push    cx
        call    print_at
        pop     cx
        inc     cx
        cmp     cx, 7
        jb      .item
        mov     dh, 16                  ; description of the highlighted item
        mov     dl, 1
        mov     si, msg_blank
        mov     bl, 0x07
        call    print_at
        movzx   bx, byte [menu_sel]
        shl     bx, 1
        mov     si, [menu_desc + bx]
        mov     dh, 16
        call    print_at
        mov     dh, 23
        mov     dl, 1
        mov     si, msg_adv_keys
        mov     bl, 0x07
        call    print_at
.key:   mov     ah, 0x00
        int     0x16
        cmp     ah, 0x48                ; up
        jne     .down
        cmp     byte [menu_sel], 0
        je      .key
        dec     byte [menu_sel]
        jmp     .draw
.down:  cmp     ah, 0x50
        jne     .enter
        cmp     byte [menu_sel], 6
        je      .key
        inc     byte [menu_sel]
        jmp     .draw
.enter: cmp     al, '9'
        jne     .ent2
        mov     byte [menu_choice], 6   ; developer: file system self-test
        jmp     .out
.ent2:  cmp     al, 13
        jne     .key
        movzx   bx, byte [menu_sel]
        mov     al, [menu_values + bx]
        mov     [menu_choice], al
.out:   mov     ax, 0x0003
        int     0x10
        mov     ah, 0x01
        mov     cx, 0x2607
        int     0x10
        ret

; print_at - DS:SI string at row DH, column DL with attribute BL, padded to 70
print_at:
        pusha
        mov     bh, 0
        mov     [pa_col], dl
        mov     byte [pa_count], 0
.c:     mov     ah, 0x02
        mov     dl, [pa_col]
        add     dl, [pa_count]
        int     0x10
        lodsb
        test    al, al
        jz      .pad
        mov     ah, 0x09
        mov     cx, 1
        int     0x10
        inc     byte [pa_count]
        jmp     .c
.pad:   cmp     byte [pa_count], 44     ; pad to a fixed width (clears an old highlight)
        jae     .done
        mov     ax, 0x0920
        mov     cx, 1
        int     0x10
        inc     byte [pa_count]
        mov     ah, 0x02
        mov     dl, [pa_col]
        add     dl, [pa_count]
        int     0x10
        jmp     .pad
.done:  popa
        ret

; ---------------------------------------------------------------------------
;  A20
; ---------------------------------------------------------------------------
enable_a20:
        mov     ax, 0x2401              ; BIOS method
        int     0x15
        in      al, 0x92                ; "fast A20" as a backup
        test    al, 2
        jnz     .ok
        or      al, 2
        and     al, 0xFE
        out     0x92, al
.ok:    ret

; ---------------------------------------------------------------------------
;  enter_unreal - give DS/ES 4 GB limits while staying in real mode.
;  Called again before every big copy in case the BIOS reset the limits.
; ---------------------------------------------------------------------------
enter_unreal:
        pushf
        cli
        push    eax
        push    bx
        push    ds
        push    es
        lgdt    [gdt_desc]
        mov     eax, cr0
        or      al, 1
        mov     cr0, eax
        jmp     short .pm
.pm:    mov     bx, 0x10
        mov     ds, bx
        mov     es, bx
        and     al, 0xFE
        mov     cr0, eax
        jmp     short .rm
.rm:    pop     es
        pop     ds
        pop     bx
        pop     eax
        popf
        ret

; ---------------------------------------------------------------------------
;  get_memory_map - E820 into the loader block (E801 fallback)
; ---------------------------------------------------------------------------
get_memory_map:
        push    es
        mov     ax, LB_SEG
        mov     es, ax
        mov     di, LB_MEMDESC
        xor     ebx, ebx
        xor     bp, bp
.loop:
        mov     dword [es:di + 20], 1
        mov     eax, 0xE820
        mov     edx, 0x534D4150
        mov     ecx, 24
        int     0x15
        jc      .end
        cmp     eax, 0x534D4150
        jne     .end
        cmp     dword [es:di + 8], 0    ; skip zero-length (low dword)
        jne     .keep
        cmp     dword [es:di + 12], 0
        je      .skip
.keep:  inc     bp
        add     di, 24
        cmp     bp, 64
        jae     .end
.skip:  test    ebx, ebx
        jnz     .loop
.end:
        test    bp, bp
        jnz     .store
        ; ---- E801 fallback: 0-640K, 1M-16M, 16M-4G
        mov     ax, 0xE801
        int     0x15
        jc      .store
        test    cx, cx
        jnz     .use_cx
        mov     cx, ax
        mov     dx, bx
.use_cx:
        mov     di, LB_MEMDESC
        mov     dword [es:di + 0], 0
        mov     dword [es:di + 4], 0
        mov     dword [es:di + 8], 0x9F000
        mov     dword [es:di + 12], 0
        mov     dword [es:di + 16], 1
        add     di, 24
        movzx   eax, cx
        shl     eax, 10
        mov     dword [es:di + 0], 0x100000
        mov     dword [es:di + 4], 0
        mov     dword [es:di + 8], eax
        mov     dword [es:di + 12], 0
        mov     dword [es:di + 16], 1
        add     di, 24
        movzx   eax, dx
        shl     eax, 16
        mov     dword [es:di + 0], 0x1000000
        mov     dword [es:di + 4], 0
        mov     dword [es:di + 8], eax
        mov     dword [es:di + 12], 0
        mov     dword [es:di + 16], 1
        mov     bp, 3
.store:
        movzx   eax, bp
        mov     [es:LB_MEMCOUNT], eax
        pop     es
        ret

; ---------------------------------------------------------------------------
;  read_sectors - EAX = LBA, CX = count (sectors of the boot medium) -> BOUNCE_SEG:0
; ---------------------------------------------------------------------------
read_sectors:
        mov     byte [dap_retry], 3
.again:
        mov     [dap_lba], eax
        mov     [dap_count], cx
        mov     word [dap_off], 0
        mov     word [dap_seg], BOUNCE_SEG
        push    eax
        push    cx
        mov     si, dap
        mov     ah, 0x42
        mov     dl, [boot_drive]
        int     0x13
        pop     cx
        pop     eax
        jnc     .ok
        dec     byte [dap_retry]
        jz      .fail
        push    eax
        xor     ax, ax                  ; reset drive and retry
        mov     dl, [boot_drive]
        int     0x13
        pop     eax
        jmp     .again
.fail:
        mov     si, msg_diskerr
        jmp     fatal
.ok:    ret

; ---------------------------------------------------------------------------
;  load_files - load every boot-table entry to FILEBUF, 4 KB aligned
; ---------------------------------------------------------------------------
load_files:
        mov     dword [load_dest], FILEBUF
        mov     word [file_index], 0
.file:
        movzx   bx, byte [file_index]
        cmp     bx, MAX_BOOT_FILES
        jae     .done
        imul    bx, bx, 48
        add     bx, boot_table_entries
        mov     eax, [bx + 4]           ; size
        test    eax, eax
        jz      .done
        mov     [file_left], eax
        mov     eax, [bx]               ; lba
        mov     [file_lba], eax

        ; record the module in the loader block
        push    es
        mov     ax, LB_SEG
        mov     es, ax
        movzx   di, byte [file_index]
        imul    di, di, 48
        add     di, LB_MODULES
        mov     si, bx
        add     si, 8
        mov     cx, 40
        rep     movsb                   ; name
        mov     eax, [load_dest]
        mov     [es:di], eax            ; PhysicalBase
        mov     eax, [bx + 4]
        mov     [es:di + 4], eax        ; Size
        movzx   eax, byte [file_index]
        inc     eax
        mov     [es:LB_MODCOUNT], eax
        pop     es

.chunk:
        mov     eax, [file_left]
        test    eax, eax
        jz      .next_file
        mov     cl, [table_shift]       ; 11 on the disc, 9 on a hard disk
        mov     edx, 1
        shl     edx, cl
        dec     edx
        add     eax, edx
        shr     eax, cl                 ; sectors left
        mov     edx, 0x10000
        shr     edx, cl                 ; sectors per 64 KB chunk
        cmp     edx, 64                 ; at most 64 per read (some BIOSes stop at 127)
        jbe     .cap
        mov     edx, 64
.cap:
        cmp     eax, edx
        jb      .part
        mov     eax, edx
.part:  mov     cx, ax
        mov     eax, [file_lba]
        push    cx
        call    read_sectors
        pop     cx

        call    enter_unreal
        movzx   eax, cx
        mov     cl, [table_shift]
        shl     eax, cl                 ; bytes read
        push    eax
        mov     ecx, eax
        shr     ecx, 2                  ; dwords
        mov     esi, BOUNCE_SEG * 16
        mov     edi, [load_dest]
        a32 rep movsd
        pop     eax

        add     [load_dest], eax
        push    eax
        mov     cl, [table_shift]
        shr     eax, cl
        add     [file_lba], eax
        pop     eax
        mov     edx, [file_left]
        sub     edx, eax
        jnc     .notneg
        xor     edx, edx
.notneg:
        mov     [file_left], edx

        call    poll_key                ; F8 can be pressed while loading
        jmp     .chunk

.next_file:
        mov     eax, [load_dest]        ; align next file to 4 KB
        add     eax, 0xFFF
        and     eax, 0xFFFFF000
        mov     [load_dest], eax
        inc     word [file_index]
        jmp     .file
.done:
        cmp     word [file_index], 0
        jne     .ret
        mov     si, msg_nofiles
        jmp     fatal
.ret:   ret

; ---------------------------------------------------------------------------
;  setup_video - choose the best VBE linear framebuffer mode
;  on a real PC: the screen's own resolution from its EDID (VBE/DDC), else the
;  biggest mode that fits the screen; in an emulator (whose EDID is made up) and
;  without EDID: 1024x768x32, 1024x768x24, 800x600x32/24, other <=1280x1024
; ---------------------------------------------------------------------------
setup_video:
        push    es
        push    fs
        mov     ax, VBE_SEG
        mov     es, ax
        mov     dword [es:0], 'VBE2'
        xor     di, di
        mov     ax, 0x4F00
        int     0x10
        cmp     ax, 0x004F
        jne     .novbe
        mov     ax, [es:4]
        mov     [vbe_version], ax
        call    read_edid
        call    read_pref_res
        push    ds                      ; the list of modes for Display settings, empty
        mov     ax, LB_SEG
        mov     ds, ax
        mov     dword [LB_VMODES], 'VMOD'
        mov     dword [LB_VMODES + 4], 0
        pop     ds
        mov     ax, [edid_w]
        mov     bx, [edid_h]
        push    ds
        mov     cx, LB_SEG
        mov     ds, cx
        mov     [LB_VMODES + 8], ax
        mov     [LB_VMODES + 10], bx
        pop     ds
        mov     ax, [pref_w]            ; (and the saved choice, for the log)
        mov     bx, [pref_h]
        push    ds
        mov     cx, LB_SEG
        mov     ds, cx
        mov     [LB_VMODES + 268], ax
        mov     [LB_VMODES + 270], bx
        pop     ds
        mov     ax, VBE_SEG
        mov     es, ax

        mov     si, [es:14]             ; mode list far pointer
        mov     ax, [es:16]
        mov     fs, ax
        mov     word [best_mode], 0xFFFF
        mov     word [best_score], 0
.mode:
        mov     cx, [fs:si]
        cmp     cx, 0xFFFF
        je      .chosen
        add     si, 2
        push    si
        push    fs
        push    cx
        mov     ax, VBE_SEG
        mov     es, ax
        mov     di, 0x200
        mov     ax, 0x4F01
        int     0x10
        pop     cx
        pop     fs
        pop     si
        cmp     ax, 0x004F
        jne     .mode
        mov     ax, [es:0x200]
        and     ax, 0x0091              ; supported + graphics + LFB
        cmp     ax, 0x0091
        jne     .mode
        cmp     byte [es:0x200 + 0x1B], 6   ; direct colour
        jne     .mode
        mov     bl, [es:0x200 + 0x19]   ; bpp
        mov     dx, 2
        cmp     bl, 32
        je      .bppok
        mov     dx, 1
        cmp     bl, 24
        je      .bppok
        jmp     .mode
.bppok:
        mov     ax, [es:0x200 + 0x12]   ; width
        mov     bx, [es:0x200 + 0x14]   ; height
        push    ds                      ; in the list for Display settings
        push    di
        mov     di, LB_SEG
        mov     ds, di
        mov     di, [LB_VMODES + 4]
        cmp     di, 64
        jae     .listed
        shl     di, 2
        mov     [LB_VMODES + 12 + di], ax
        mov     [LB_VMODES + 14 + di], bx
        inc     word [LB_VMODES + 4]
.listed:
        pop     di
        pop     ds
        cmp     word [pref_w], 0        ; the one chosen in Display settings, above all
        je      .nopref
        cmp     ax, [pref_w]
        jne     .nopref
        cmp     bx, [pref_h]
        jne     .nopref
        add     dx, 0x8000
        jmp     .score
.nopref:
        cmp     word [edid_w], 0
        je      .classic
        cmp     ax, [edid_w]            ; the screen's own resolution
        jne     .fit
        cmp     bx, [edid_h]
        jne     .fit
        add     dx, 0x4000
        jmp     .score
.fit:   cmp     ax, [edid_w]            ; else the biggest that fits on it
        ja      .mode
        cmp     bx, [edid_h]
        ja      .mode
        cmp     ax, 640
        jb      .mode
        push    ax
        add     ax, bx
        shr     ax, 2
        add     dx, ax
        pop     ax
        jmp     .score
.classic:
        cmp     ax, 1024
        jne     .not1024
        cmp     bx, 768
        jne     .not1024
        add     dx, 100
        jmp     .score
.not1024:
        cmp     ax, 800
        jne     .other
        cmp     bx, 600
        jne     .other
        add     dx, 50
        jmp     .score
.other:
        cmp     ax, 640
        jb      .mode
        cmp     ax, 1280
        ja      .mode
        cmp     bx, 1024
        ja      .mode
        add     dx, 10
.score:
        cmp     dx, [best_score]
        jbe     .mode
        mov     [best_score], dx
        mov     [best_mode], cx
        jmp     .mode

.chosen:
        mov     cx, [best_mode]
        cmp     cx, 0xFFFF
        je      .novbe
        mov     ax, VBE_SEG
        mov     es, ax
        mov     di, 0x200
        mov     ax, 0x4F01
        int     0x10

        ; fill the framebuffer descriptor before switching (BIOS text dies)
        push    ds
        mov     ax, LB_SEG
        mov     ds, ax
        mov     eax, [es:0x200 + 0x28]
        mov     [LB_FB + 0], eax                    ; PhysicalBase
        movzx   eax, word [es:0x200 + 0x12]
        mov     [LB_FB + 4], eax                    ; Width
        movzx   eax, word [es:0x200 + 0x14]
        mov     [LB_FB + 8], eax                    ; Height
        movzx   eax, word [es:0x200 + 0x10]
        mov     [LB_FB + 12], eax                   ; Pitch (VBE 2)
        movzx   eax, byte [es:0x200 + 0x19]
        mov     [LB_FB + 16], eax                   ; Bpp
        mov     al, [es:0x200 + 0x20]
        mov     [LB_FB + 20], al                    ; red pos
        mov     al, [es:0x200 + 0x1F]
        mov     [LB_FB + 21], al                    ; red size
        mov     al, [es:0x200 + 0x22]
        mov     [LB_FB + 22], al
        mov     al, [es:0x200 + 0x21]
        mov     [LB_FB + 23], al
        mov     al, [es:0x200 + 0x24]
        mov     [LB_FB + 24], al
        mov     al, [es:0x200 + 0x23]
        mov     [LB_FB + 25], al
        movzx   eax, cx
        mov     [LB_FB + 28], eax
        pop     ds

        cmp     word [vbe_version], 0x0300          ; VBE 3: linear pitch
        jb      .set
        movzx   eax, word [es:0x200 + 0x32]
        test    eax, eax
        jz      .set
        push    ds
        mov     bx, LB_SEG
        mov     ds, bx
        mov     [LB_FB + 12], eax
        pop     ds
.set:
        mov     bx, cx
        or      bx, 0x4000              ; use LFB
        mov     ax, 0x4F02
        int     0x10
        cmp     ax, 0x004F
        jne     .novbe
        pop     fs
        pop     es
        ret
.novbe:
        pop     fs
        pop     es
        mov     si, msg_novbe
        jmp     fatal

; ---------------------------------------------------------------------------
;  read_pref_res - a "Resolution=WxH" line in EDITION.INI, which Display settings
;  writes on a PC whose resolution can only change at start-up (Milestone 35)
; ---------------------------------------------------------------------------
read_pref_res:
        pushad
        push    es
        mov     word [pref_w], 0
        mov     word [pref_h], 0
        call    enter_unreal
        mov     ax, LB_SEG
        mov     es, ax
        mov     cx, [es:LB_MODCOUNT]
        xor     bx, bx
.mod:   cmp     bx, cx
        jae     .done
        imul    di, bx, 48
        add     di, LB_MODULES
        mov     esi, [es:di + 40]       ; PhysicalBase
        mov     edx, [es:di + 44]       ; Size
        inc     bx
        cmp     edx, 4096
        ja      .mod
        cmp     edx, 16
        jb      .mod
        push    es
        xor     ax, ax
        mov     es, ax                  ; (still 4 GB long: unreal)
        sub     edx, 11
.at:    push    bx
        mov     ebx, esi
        mov     di, res_key
        mov     bp, 11
.cmp:   mov     al, [es:ebx]
        cmp     al, [di]
        jne     .no
        inc     ebx
        inc     di
        dec     bp
        jnz     .cmp
        mov     esi, ebx                ; just past "Resolution="
        pop     bx
        call    .num
        mov     [pref_w], ax
        mov     al, [es:esi]
        or      al, 0x20
        cmp     al, 'x'
        jne     .bad
        inc     esi
        call    .num
        mov     [pref_h], ax
        jmp     .found
.no:    pop     bx
        inc     esi
        dec     edx
        jnz     .at
        pop     es
        jmp     .mod
.bad:   mov     word [pref_w], 0
.found: pop     es
.done:  pop     es
        popad
        ret
.num:   xor     ax, ax                  ; decimal digits at es:esi into ax
.dig:   movzx   bp, byte [es:esi]
        sub     bp, '0'
        cmp     bp, 9
        ja      .ndone
        imul    ax, ax, 10
        add     ax, bp
        inc     esi
        jmp     .dig
.ndone: ret

; ---------------------------------------------------------------------------
;  read_edid - the monitor's preferred (native) resolution into edid_w/edid_h,
;  through VBE/DDC; left 0 in emulators (their VBE BIOS names itself) or when
;  the BIOS can't read it.  ES = VBE_SEG with the controller info at 0.
; ---------------------------------------------------------------------------
read_edid:
        mov     word [edid_w], 0
        mov     word [edid_h], 0
        push    ds
        lds     si, [es:6]              ; the OEM string
        mov     eax, [si]
        pop     ds
        and     eax, 0x00FFFFFF
        cmp     eax, 'Sea'              ; SeaBIOS (QEMU)
        je      .no
        cmp     eax, 'Vir'              ; VirtualBox
        je      .no
        cmp     eax, 'Ora'              ; Oracle VM VirtualBox
        je      .no
        cmp     eax, 'Boc'              ; Bochs
        je      .no
        cmp     eax, 'VMw'              ; VMware
        je      .no
        cmp     eax, 'QEM'
        je      .no
        mov     ax, 0x4F15              ; DDC: read EDID block 0
        mov     bl, 0x01
        xor     cx, cx
        xor     dx, dx
        mov     di, 0x400
        push    es
        int     0x10
        pop     es
        cmp     ax, 0x004F
        jne     .no
        cmp     dword [es:0x400], 0xFFFFFF00    ; header 00 FF FF FF FF FF FF 00
        jne     .no
        cmp     word [es:0x400 + 54], 0         ; the first detailed timing is the preferred one
        je      .no
        movzx   ax, byte [es:0x400 + 58]
        and     al, 0xF0
        shl     ax, 4
        mov     al, [es:0x400 + 56]
        movzx   bx, byte [es:0x400 + 61]
        and     bl, 0xF0
        shl     bx, 4
        mov     bl, [es:0x400 + 59]
        cmp     ax, 640
        jb      .no
        cmp     bx, 480
        jb      .no
        cmp     ax, 2560                ; the desktop is drawn in software: no 4K
        jbe     .wok
        mov     ax, 2560
.wok:   cmp     bx, 1600
        jbe     .hok
        mov     bx, 1600
.hok:   mov     [edid_w], ax
        mov     [edid_h], bx
.no:    ret

; ---------------------------------------------------------------------------
;  32-bit entry
; ---------------------------------------------------------------------------
bits 32
pm_entry:
        mov     ax, 0x10
        mov     ds, ax
        mov     es, ax
        mov     fs, ax
        mov     gs, ax
        mov     ss, ax
        mov     esp, 0x00090000

        mov     edi, __bss_start        ; BIOS does not zero our .bss
        mov     ecx, __bss_end
        sub     ecx, edi
        xor     eax, eax
        rep     stosb

        movzx   eax, byte [boot_drive]
        mov     [LOADER_BLOCK + LB_BOOTDRIVE], eax
        push    LOADER_BLOCK
        call    OslMain
.hang:  cli
        hlt
        jmp     .hang

; ---------------------------------------------------------------------------
;  efi_entry - the UEFI boot manager (boot/efi) copied us to 0x7C00, filled the
;  loader block in itself (memory map, framebuffer, boot files, options, EFI
;  details) and jumps here in 32-bit protected mode with flat 0x08/0x10 segments
; ---------------------------------------------------------------------------
efi_entry:
        cli
        mov     ax, 0x10
        mov     ds, ax
        mov     es, ax
        mov     fs, ax
        mov     gs, ax
        mov     ss, ax
        mov     esp, 0x00090000
        mov     edi, __bss_start
        mov     ecx, __bss_end
        sub     ecx, edi
        xor     eax, eax
        rep     stosb
        push    LOADER_BLOCK
        call    OslMain
        jmp     pm_entry.hang

; ---------------------------------------------------------------------------
;  data
; ---------------------------------------------------------------------------
align 8
gdt:
        dq      0
        dq      0x00CF9A000000FFFF      ; 0x08 code, flat 4 GB, 32-bit
        dq      0x00CF92000000FFFF      ; 0x10 data, flat 4 GB
gdt_desc:
        dw      gdt_desc - gdt - 1
        dd      gdt

align 4
dap:            db 0x10, 0
dap_count:      dw 0
dap_off:        dw 0
dap_seg:        dw 0
dap_lba:        dd 0, 0
dap_retry:      db 0

boot_drive:     db 0
align 4
load_dest:      dd 0
file_left:      dd 0
file_lba:       dd 0
file_index:     dw 0
vbe_version:    dw 0
best_mode:      dw 0
best_score:     dw 0
pref_w:         dw 0
pref_h:         dw 0
res_key:        db 'Resolution='
edid_w:         dw 0
edid_h:         dw 0

want_menu:      db 0
menu_start:     dd 0
menu_choice:    db 0
menu_sel:       db 0
dots:           db 0
pa_col:         db 0
pa_count:       db 0
usb_boot:       db 0
msg_usb:        db "Starting ApexOS from the USB drive...", 0
ramcd_name:     db "\APEX\RAMCD.ISO", 0
ramcd_name_end:
ramfat_name:    db "\APEX\RAMFAT.IMG", 0
ramfat_name_end:
msg_presskey:   db "Press any key to boot from CD or DVD", 0
msg_dot:        db ".", 0
msg_diskerr:    db 13, 10, "A disk read error occurred.", 0
msg_nofiles:    db 13, 10, "The boot table is empty.", 0
msg_adv_title:  db "Advanced Boot Options", 0
msg_adv_for:    db "Choose Advanced Options for: ApexOS", 0
msg_adv_help:   db "(Use the arrow keys to highlight your choice.)", 0
msg_adv_keys:   db "ENTER=Choose", 0
msg_blank:      db "                                                                              ", 0
m_safe:         db "Safe Mode", 0
m_nosound:      db "Start without sound drivers", 0
m_nodisk:       db "Start without disk drivers", 0
m_nomouse:      db "Start without mouse integration", 0
m_wlansim:      db "Start with simulated Wi-Fi (test networks)", 0
m_bootlog:      db "Show boot messages (for troubleshooting)", 0
m_normal:       db "Start ApexOS Normally", 0
d_safe:         db "Description: Start ApexOS with only the core drivers (no sound, disks or mouse integration).", 0
d_nosound:      db "Description: Start ApexOS without the sound card drivers.", 0
d_nodisk:       db "Description: Start ApexOS without hard disk and CD drivers (no C: or D:).", 0
d_nomouse:      db "Description: Use the plain PS/2 mouse driver only.", 0
d_wlansim:      db "Description: Pretend Wi-Fi with test networks (ApexNet's key: apexos-wifi).", 0
d_bootlog:      db "Description: Show ApexOS's startup messages on the screen instead of the animation.", 0
d_normal:       db "Description: Start ApexOS with all of its regular settings.", 0
align 2
menu_items:     dw m_safe, m_nosound, m_nodisk, m_nomouse, m_wlansim, m_bootlog, m_normal
menu_desc:      dw d_safe, d_nosound, d_nodisk, d_nomouse, d_wlansim, d_bootlog, d_normal
menu_values:    db 2, 3, 4, 5, 7, 8, 1
msg_novbe:      db 13, 10, "No VESA 2.0 linear framebuffer mode (32/24-bit) found.", 0
msg_halt:       db 13, 10, "ApexOS cannot start.", 0

; the UEFI boot manager finds efi_entry here
align 4
                db 'APXEFIEN'
                dd efi_entry

; boot file table, filled in by tools/mkiso.py for the disc and by Setup for
; a hard disk (kernel must be entry 0). Sector size is 1 << table_shift.
align 16
                db 'APXBOOTTABLE'
                dd MAX_BOOT_FILES
table_shift:    dd 11
image_sectors:  dd 0                    ; the whole disc, in CD sectors (for a USB start)
boot_table_entries:
                times MAX_BOOT_FILES * 48 db 0
fat_lba:        dd 0                    ; MTLD_F32: where the FAT32 drive starts, and how much of it is used
fat_bytes:      dd 0
