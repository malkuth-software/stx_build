// MIR.Core module 2, `os`: __chkstk for Windows on AArch64, which MIR links
// without a C runtime. The compiler calls it before reserving a frame of more
// than one page, with the frame size in x15 in units of 16 bytes, and then
// subtracts x15 * 16 from sp itself. It touches every 4 KiB page below sp
// down to the frame's lowest page, in order, so the guard page below the
// committed stack moves down one page at a time instead of being skipped. It
// is a leaf that never moves sp and preserves every register but x16, x17 and
// the flags, as the Windows ARM64 ABI allows it.

    .text
    .globl  __chkstk
    .def    __chkstk
    .scl    2
    .type   32
    .endef
    .p2align 2
__chkstk:
    // x16: bytes still to probe; x17: the address being touched.
    lsl     x16, x15, #4
    mov     x17, sp
1:
    sub     x17, x17, #0x1000
    subs    x16, x16, #0x1000
    ldr     xzr, [x17]
    b.gt    1b
    ret
