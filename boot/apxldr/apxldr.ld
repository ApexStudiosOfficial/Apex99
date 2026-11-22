/* APXLDR.BIN layout: flat binary loaded by the BIOS at 0000:7C00 */
OUTPUT_FORMAT(elf32-i386)
ENTRY(_start16)
SECTIONS
{
    . = 0x7C00;
    .stub   : { *(.stub) }
    .text   : { *(.text*) }
    .rodata : { *(.rodata*) }
    .data   : { *(.data*) }
    . = ALIGN(4);
    __bss_start = .;
    .bss    : { *(.bss*) *(COMMON) }
    __bss_end = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
