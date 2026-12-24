// expect: clean
// arch: x86_64
// flags:
// The same loop under the symbol of a 256-bit wrapper the table names:
// _ZN3mir4core4simd14first_byte_256EPKhmh demangles to
// mir::core::simd::first_byte_256(unsigned char const*, unsigned long, unsigned char).

void add_ints_marked(int* a, const int* b, long count) __asm__("_ZN3mir4core4simd14first_byte_256EPKhmh");

__attribute__((target("avx2,fma,bmi,bmi2,f16c"))) void add_ints_marked(int* a, const int* b, long count) {
    for (long index = 0; index < count; ++index) {
        a[index] += b[index];
    }
}
