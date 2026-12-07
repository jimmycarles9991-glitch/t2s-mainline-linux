.section .text
.globl _start
_start:
    b entry
    .space 0x38
    .long 0x644d5241
    .long 0

entry:
    /* x0 = bootloader framebuffer */
    movz x0, #0xfa00, lsl #16

    /* x1 = opaque magenta ARGB */
    movz x1, #0xffff
    movk x1, #0xffff, lsl #16

    /* Fill first 1 MiB only. No display-controller MMIO. */
    movz x2, #0xfb00, lsl #16

1:
    str w1, [x0]
    add x0, x0, #4
    cmp x0, x2
    b.lo 1b

2:
    wfi
    b 2b
