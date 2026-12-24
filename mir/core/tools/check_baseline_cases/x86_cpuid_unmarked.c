// expect: flagged
// arch: x86_64
// flags:
// cpuid in a function the table does not name.

void read_cpuid(unsigned leaf, unsigned* out) {
    unsigned a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(leaf), "c"(0));
    out[0] = a;
    out[1] = b;
    out[2] = c;
    out[3] = d;
}
