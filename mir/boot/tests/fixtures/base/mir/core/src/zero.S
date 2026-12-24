    .text
    .globl core_zero
    .type core_zero, @function
core_zero:
    xorl %eax, %eax
    ret
    .size core_zero, .-core_zero
    .section .note.GNU-stack,"",@progbits
