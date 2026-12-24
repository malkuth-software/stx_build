// expect: flagged
// arch: aarch64
// flags:
// Reading the reserved register x18 through inline assembly.

long read_x18(void) {
    long value;
    __asm__ volatile("mov %0, x18" : "=r"(value));
    return value;
}
