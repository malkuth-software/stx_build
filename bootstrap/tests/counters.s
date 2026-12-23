// Apple Silicon Instruments category checks, run only after the builds.
// a: independent adds. b: unpredictable branch. c: dependent divisions.
// d: a widely spaced sequence of direct jumps. Supply exactly one letter.
.text
.globl _main
.p2align 4
_main:
    cmp w0,#2
    b.eq 0f
    mov w0,#1
    ret
0:
    ldr x8,[x1,#8]
    ldrb w8,[x8]
    mov x9,#41
    mov x10,#3
    mov x11,#13
    mov x12,#13
    mov x13,#7
    mov x14,#13
    mov x15,#2
    movz x4,#15000,lsl #16
    cmp w8,#97
    b.eq 1f
    cmp w8,#98
    b.eq 2f
    cmp w8,#100
    b.eq 5f
    movz x4,#450,lsl #16
3:
    .rept 32
    udiv x9,x10,x9
    add x9,x9,x10
    .endr
    subs x4,x4,#1
    b.ne 3b
    mov w0,#0
    ret
1:
    .rept 8
    add x9,x9,#1
    add x10,x10,#3
    add x11,x11,#5
    add x12,x12,#7
    add x13,x13,#9
    add x14,x14,#11
    add x15,x15,#13
    .endr
    subs x4,x4,#1
    b.ne 1b
    mov w0,#0
    ret
2:
    movz x4,#11000,lsl #16
6:
    eor x9,x9,x9,lsl #13
    eor x9,x9,x9,lsr #7
    eor x9,x9,x9,lsl #17
    tbnz x9,#19,4f
    add x10,x10,#1
4:
    add x11,x11,#1
    subs x4,x4,#1
    b.ne 6b
    mov w0,#0
    ret

5:
    movz x4,#2,lsl #16
8:
    .rept 2048
    b 7f
    .p2align 9
7:
    .endr
    subs x4,x4,#1
    b.eq 9f
    b 8b
9:
    mov w0,#0
    ret
