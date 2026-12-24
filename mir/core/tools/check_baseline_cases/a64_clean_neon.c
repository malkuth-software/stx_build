// expect: clean
// arch: aarch64
// flags:
// Integer, float and vectorizable integer code for Armv8.0-A: Advanced SIMD
// and floating point only.

float sum_floats(const float* values, long count) {
    float total = 0;
    for (long index = 0; index < count; ++index) {
        total += values[index];
    }
    return total;
}

void add_ints(int* a, const int* b, long count) {
    for (long index = 0; index < count; ++index) {
        a[index] += b[index];
    }
}

unsigned long long mix(unsigned long long x, unsigned long long y) {
    return (x * 31 + y) ^ (x >> 7) ^ (unsigned long long)__builtin_ctzll(y | 1);
}
