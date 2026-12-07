	.section .text
	.globl _start
_start:
	movz	x0, #0x8b08, lsl #16
	mov	x1, xzr
	mov	x2, xzr
	mov	x3, xzr
	movz	x9, #0x800b, lsl #16
	movk	x9, #0x8000
	br	x9
