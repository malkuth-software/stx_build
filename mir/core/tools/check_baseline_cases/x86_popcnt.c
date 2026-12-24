// expect: flagged
// arch: x86_64
// flags: -mpopcnt
// __builtin_popcountll compiled for POPCNT emits popcnt, outside the baseline.

int count_bits(unsigned long long value) {
    return __builtin_popcountll(value);
}
