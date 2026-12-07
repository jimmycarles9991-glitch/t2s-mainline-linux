// Probe stub for Galaxy S21+ (SM-G996B). Entered by LK as the "kernel".
// Layout of the kernel section in boot.img:  [ this stub, padded to PAYLOAD_OFF ][ stock kernel ]
// Position independent: no absolute pointers anywhere (linked at 0, -mcmodel=tiny).
// MMU/D-cache may be off: every access is aligned (-mstrict-align, general regs only).

	.section .text.head, "ax"
	.globl _start
_start:
	b	entry			// 0x00 code0 (arm64 Image header, so a header check passes)
	.long	0			// 0x04 code1
	.quad	0			// 0x08 text_offset
	.quad	__image_size		// 0x10 image_size
	.quad	0			// 0x18 flags
	.quad	0			// 0x20
	.quad	0			// 0x28
	.quad	0			// 0x30
	.long	0x644d5241		// 0x38 magic "ARM\x64"
	.long	0			// 0x3c
	.globl	cfg
cfg:
	.quad	0x200000		// 0x40 payload_off: stock kernel = base + payload_off (patched by pack.py)
	.long	3000			// 0x48 delay_ms before handing over (0 = none)
	.long	0			// 0x4c flags (bit0: skip framebuffer, bit1: skip display reads, bit2: unmask DECON trigger during hold, bit3: bars as a8b8g8r8, bit4: keep trigger unmasked at hand-over, bit5: mainline hand-over)
	.quad	0			// 0x50 kernel_off: mainline Image offset from stub base (0 = stock path)
	.long	0			// 0x58 kernel_size (bytes in the file)
	.long	0			// 0x5c dtb_size
	.quad	0			// 0x60 dtb_off

entry:
	mov	x19, x0			// keep boot-protocol registers for the real kernel
	mov	x20, x1
	mov	x21, x2
	mov	x22, x3
	adr	x23, _start		// runtime base of the stub
	movz	x9, #0x8f04, lsl #16	// stack top = end of ramoops (pmsg tail), 0x8f040000
	mov	sp, x9
	sub	sp, sp, #0x100
	mov	x0, sp			// struct probe *
	stp	x19, x20, [x0, #0x00]
	stp	x21, x22, [x0, #0x10]
	mov	x1, x23
	bl	probe			// C: fills in sysregs, draws, writes pstore, waits
	adr	x9, cfg
	ldr	w10, [x9, #12]
	tbz	w10, #5, 2f		// bit5: mainline hand-over
	ldr	x9, [sp, #0x80]		// relocated Image entry
	ldr	x0, [sp, #0x88]		// DTB physical address
	mov	x1, xzr
	mov	x2, xzr
	mov	x3, xzr
	msr	daifset, #0xf
	ic	iallu
	dsb	nsh
	isb
	br	x9
2:
	ldp	x0, x1, [sp, #0x00]	// restore x0..x3 untouched
	ldp	x2, x3, [sp, #0x10]
	adr	x9, cfg
	ldr	x9, [x9]		// payload_off
	adr	x10, _start
	add	x9, x9, x10		// payload entry
	ic	iallu
	dsb	nsh
	isb
	br	x9

// ---- EL1 exception vectors for the CNTFRQ test: record count/ESR/ELR at 0x8f03e000, skip the faulting insn ----
        .balign 2048
        .globl  vectors
vectors:
        .rept   16
        .balign 128
        b       exc_handler
        .endr
exc_handler:
        stp     x0, x1, [sp, #-16]!
        stp     x2, x3, [sp, #-16]!
        mrs     x0, esr_el1
        mrs     x1, elr_el1
        movz    x2, #0x8f03, lsl #16
        movk    x2, #0xe000
        ldr     x3, [x2]
        add     x3, x3, #1
        str     x3, [x2]
        str     x0, [x2, #8]
        str     x1, [x2, #16]
        add     x1, x1, #4
        msr     elr_el1, x1
        ldp     x2, x3, [sp], #16
        ldp     x0, x1, [sp], #16
        eret
