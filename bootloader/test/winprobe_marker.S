.section .text
.globl _start

_start:
    b entry
    .space 0x38
    .long 0x644d5241
    .long 0

entry:
    /* ramoops base = 0x8f000000 */
    movz x0, #0x8f00, lsl #16

    /* signature */
    movz x1, #0x4347
    movk x1, #0x4244, lsl #16
    str w1, [x0]

    /* start = 0 */
    str wzr, [x0, #4]

    /* size = 16 */
    mov w1, #16
    str w1, [x0, #8]

    /* data = unmistakable execution marker */
    movz x1, #0x4e57
    movk x1, #0x4649, lsl #16
    str w1, [x0, #12]

    movz x1, #0x424d
    movk x1, #0x4b52, lsl #16
    str w1, [x0, #16]

    /* push writes out of cache */
    dc civac, x0
    add x2, x0, #4
    dc civac, x2
    add x2, x0, #8
    dc civac, x2
    add x2, x0, #12
    dc civac, x2
    add x2, x0, #16
    dc civac, x2
    dsb sy

1:
    wfi
    b 1b
