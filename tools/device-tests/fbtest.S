/*
 * fbtest.S - minimal bare-metal arm64 payload in Linux "Image" format.
 * Loaded with kexec-tools, entered at EL1, MMU off, x0 = DTB phys addr.
 * Paints the bootloader framebuffer (0xfa000000) with 12 vertical colour
 * stripes assuming a row stride of 1080 pixels (4320 bytes). If the real
 * hardware stride is larger (e.g. 4352 bytes = 1088 px) the stripes will
 * shear diagonally. Then parks the CPU forever (hard reset to leave).
 */
        .text
        .globl  _start
_start:
        b       start                   /* code0 */
        .word   0                       /* code1 */
        .quad   0                       /* text_offset */
        .quad   0x1000                  /* image_size */
        .quad   0xA                     /* flags: LE, 4K pages, any placement */
        .quad   0                       /* res2 */
        .quad   0                       /* res3 */
        .quad   0                       /* res4 */
        .word   0x644d5241              /* magic "ARM\x64" */
        .word   0                       /* res5 */

start:
        msr     daifset, #0xf           /* keep exceptions masked */
        ldr     x0, =0xfa000000         /* framebuffer base */
        mov     x10, #2427              /* rows of 1080 px that fit the 10 MiB window */
1:      mov     x11, #0                 /* stripe index */
2:      adr     x12, palette
        ldr     w13, [x12, x11, lsl #2]
        mov     x14, #90                /* 90 px per stripe, 12 stripes = 1080 px */
3:      str     w13, [x0], #4
        subs    x14, x14, #1
        b.ne    3b
        add     x11, x11, #1
        cmp     x11, #12
        b.ne    2b
        subs    x10, x10, #1
        b.ne    1b
park:   wfe
        b       park

        .balign 4
palette:                                /* XRGB8888 */
        .word   0x00ffffff              /* white   (leftmost: orientation marker) */
        .word   0x00ff0000              /* red */
        .word   0x0000ff00              /* green */
        .word   0x000000ff              /* blue */
        .word   0x00ffff00              /* yellow */
        .word   0x0000ffff              /* cyan */
        .word   0x00ff00ff              /* magenta */
        .word   0x00ff8000              /* orange */
        .word   0x00808080              /* grey */
        .word   0x00800000              /* dark red */
        .word   0x00008000              /* dark green */
        .word   0x00000080              /* dark blue (rightmost) */

        .ltorg
        .balign 0x1000                  /* pad file to image_size */
