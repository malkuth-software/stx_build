    .text
    .globl core_one
    .type core_one, @function
core_one:
    movl $1, %eax
    ret
    .size core_one, .-core_one
    .section .note.GNU-stack,"",@progbits
