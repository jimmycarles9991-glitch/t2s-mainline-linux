	.section .text
	.globl _start
_start:
	b	main
	.long	0
	.quad	0			// text_offset
	.quad	0x300000		// image_size (file is smaller: bss beyond)
	.quad	0x0a
	.quad	0
	.quad	0
	.quad	0
	.long	0x644d5241
	.long	0
main:
	adr	x19, _start
	mov	x20, x0
	mov	x21, x1
	mov	x22, x2
	mov	x23, x3
	mrs	x24, daif
	ldr	w25, [x20]		// DTB magic as stored in memory
	movz	x26, #0x0900, lsl #16
	adrp	x27, tail
	add	x27, x27, :lo12:tail
	ldrb	w28, [x27]		// last byte of the Image file
	mov	x0, #'P'
	bl	putc
	mov	x0, x19
	bl	puthex
	mov	x0, #'D'
	bl	putc
	mov	x0, x20
	bl	puthex
	mov	x0, #'M'
	bl	putc
	mov	x0, x25
	bl	puthex
	mov	x0, #'T'
	bl	putc
	mov	x0, x28
	bl	puthex
	mov	x0, #'Z'
	bl	putc
	orr	x0, x21, x22
	orr	x0, x0, x23
	bl	puthex
	mov	x0, #'F'
	bl	putc
	mov	x0, x24
	bl	puthex
	mov	x0, #10
	bl	putc
1:	wfi
	b	1b
putc:	strb	w0, [x26]
	ret
puthex:	mov	x4, x30
	mov	x5, x0
	mov	x6, #60
2:	lsr	x0, x5, x6
	and	x0, x0, #15
	cmp	x0, #10
	b.lt	3f
	add	x0, x0, #7
3:	add	x0, x0, #'0'
	strb	w0, [x26]
	subs	x6, x6, #4
	b.ge	2b
	mov	x30, x4
	ret
	.balign 8
	.fill	0x180000-(.-_start)-1, 1, 0x11
tail:	.byte	0xBB
