// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#define PORTMAN_NAME(left, right) left##right
unsigned PORTMAN_NAME(accumulate_, samples)(const unsigned seed) {
    unsigned value = seed;
    for (unsigned step = 0U; step < 64U; ++step) {
        const unsigned product = value * 1664525U;
        value = product + 1013904223U;
    }
    return value;
}
