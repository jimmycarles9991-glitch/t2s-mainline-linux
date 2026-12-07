	.section .text
	.globl _start
_start:
	movz	x0, #0x1111, lsl #48
	movk	x0, #0x2222
	movz	x1, #0x3333, lsl #32
	movz	x2, #0x4444, lsl #16
	movz	x3, #0x5555
	movz	x9, #0x8008, lsl #16	// stub at 0x80080000
	br	x9
