// expect: clean
// arch: x86_64
// flags:
// cpuid inside mir_simd_cpuid, which the table allows.

void mir_simd_cpuid(unsigned leaf, unsigned subleaf, unsigned* out) {
    unsigned a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(leaf), "c"(subleaf));
    out[0] = a;
    out[1] = b;
    out[2] = c;
    out[3] = d;
}
