// expect: flagged
// arch: aarch64
// flags: -march=armv8.2-a+fp16
// Half-precision arithmetic (fadd h0, h0, h1).

_Float16 add_halves(_Float16 a, _Float16 b) {
    return a + b;
}
