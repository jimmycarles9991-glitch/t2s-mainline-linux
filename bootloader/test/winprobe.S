.section .text
.globl _start
_start:
    b entry
    .space 0x38
    .long 0x644d5241
    .long 0

entry:
    movz x0, #0xfa00, lsl #16
    movz x1, #0xffff
    movk x1, #0x0000
    movz x2, #0x19f0, lsl #16
    movz x3, #0x3061

1:
    str w1, [x0]
    add x0, x0, #4
    movz x4, #0xfb00, lsl #16
    cmp x0, x4
    b.lo 1b

    str w3, [x2, #0x30]

2:
    wfi
    b 2b
