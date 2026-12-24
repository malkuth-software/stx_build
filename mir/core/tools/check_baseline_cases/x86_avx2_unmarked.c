// expect: flagged
// arch: x86_64
// flags:
// An AVX2 loop in a function the exception table does not name.

__attribute__((target("avx2"))) void add_ints_avx2(int* a, const int* b, long count) {
    for (long index = 0; index < count; ++index) {
        a[index] += b[index];
    }
}
