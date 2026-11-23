/* the UEFI boot manager's PE layout: code, read-only data, data (with the zeroed part as file
   bytes: shim wants .data in the file), .sbat for shim; ld adds .reloc */
SECTIONS
{
    . = SIZEOF_HEADERS;
    . = ALIGN(__section_alignment__);
    .text __image_base__ + . : { *(.text*) }
    .rdata ALIGN(__section_alignment__) : { *(.rodata*) *(.rdata*) }
    .data ALIGN(__section_alignment__) : { *(.data*) *(.bss*) *(COMMON) BYTE(0) }
    .sbat ALIGN(__section_alignment__) : { *(.sbat) }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.idata*) }
}
