// MIR.Core module 2, `os`: __chkstk for Windows x86-64, which MIR links
// without a C runtime. The compiler calls it before reserving a frame of more
// than one page, with the frame size in rax, and then subtracts rax from rsp
// itself. It touches every 4 KiB page from the caller's stack pointer down to
// rsp - rax, in order, so the guard page below the committed stack moves down
// one page at a time instead of being skipped. It preserves every register
// but the flags, as the Microsoft x64 ABI requires of it. Unwind data is
// given for the two pushes.

    .text
    .globl  __chkstk
    .def    __chkstk
    .scl    2
    .type   32
    .endef
    .p2align 4
    .seh_proc __chkstk
__chkstk:
    pushq   %rcx
    .seh_pushreg %rcx
    pushq   %rax
    .seh_pushreg %rax
    .seh_endprologue
    // rcx: the caller's stack pointer before its call (two pushes and the
    // return address above rsp).
    leaq    24(%rsp), %rcx
    cmpq    $0x1000, %rax
    jb      2f
1:
    subq    $0x1000, %rcx
    testq   %rcx, (%rcx)
    subq    $0x1000, %rax
    cmpq    $0x1000, %rax
    ja      1b
2:
    subq    %rax, %rcx
    testq   %rcx, (%rcx)
    popq    %rax
    popq    %rcx
    ret
    .seh_endproc
