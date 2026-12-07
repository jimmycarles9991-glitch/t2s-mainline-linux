	.section .text
	.globl _start
_start:
	movz	x9, #0x8000, lsl #16
	add	x9, x9, #0x2000
	stp	x0, x1, [x9]
	stp	x2, x3, [x9, #16]
	movz	x10, #0x4f4b		// "OK"
	str	x10, [x9, #32]
	movz	x11, #0x0900, lsl #16	// PL011
	mov	w12, #'K'
	strb	w12, [x11]
1:	wfi
	b	1b
