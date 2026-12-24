// expect: clean
// arch: aarch64
// flags: -march=armv8.1-a -mno-outline-atomics
// The same atomic inside a function named as an outline-atomics helper,
// where the table allows LSE.

long __aarch64_ldadd8_acq_rel(long amount, long* counter) {
    return __atomic_fetch_add(counter, amount, __ATOMIC_SEQ_CST);
}
