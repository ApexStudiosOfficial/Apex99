/* kmerge.ld - put every .rodata.* input section into one .rodata output section (Milestone 31): GNU ld
   otherwise gives each one its own 4 KB-aligned PE section, which wasted about a megabyte of the kernel image */
SECTIONS
{
  .rodata BLOCK(__section_alignment__) : { *(.rodata) *(.rodata.*) }
}
INSERT AFTER .data;
