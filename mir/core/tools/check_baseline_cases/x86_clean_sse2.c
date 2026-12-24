// expect: clean
// arch: x86_64
// flags:
// Integer, double and vectorizable integer code with no target attribute:
// nothing beyond SSE2 may appear.

double sum_doubles(const double* values, long count) {
    double total = 0;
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
    return (x * 31 + y) ^ (x >> 7);
}
