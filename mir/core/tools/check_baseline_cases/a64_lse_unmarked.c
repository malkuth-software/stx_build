// expect: flagged
// arch: aarch64
// flags: -march=armv8.1-a -mno-outline-atomics
// An LSE atomic (ldaddal) inline, outside the outline-atomics helpers.

long fetch_add(long* counter, long amount) {
    return __atomic_fetch_add(counter, amount, __ATOMIC_SEQ_CST);
}
