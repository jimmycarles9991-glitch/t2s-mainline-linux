ENTRY(_start)
SECTIONS
{
	. = 0;
	.text   : { *(.text.head) *(.text .text.*) }
	.rodata : { *(.rodata .rodata.*) }
	.data   : { *(.data .data.*) }
	__image_size = ABSOLUTE(.);
	/DISCARD/ : { *(.bss .bss.* COMMON) *(.comment) *(.note*) *(.eh_frame*) }
}
