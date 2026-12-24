// expect: flagged
// arch: x86_64
// flags:
// AVX-512 under a 256-bit wrapper's symbol: the exception allows AVX2, never
// zmm registers or EVEX encoding.

typedef int Sixteen __attribute__((vector_size(64)));

void add_sixteen(Sixteen* a, const Sixteen* b) __asm__("_ZN3mir4core4simd14first_byte_256EPKhmh");

__attribute__((target("avx512f"))) void add_sixteen(Sixteen* a, const Sixteen* b) {
    *a = *a + *b;
}
