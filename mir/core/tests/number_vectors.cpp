// Hand-checked hard cases for MIR.Core's IEEE 754 arithmetic, each with
// its source and the derivation of its expected value. number_test.cpp
// evaluates every record with the rules it names and compares bits and
// flags.
//
// A record is the float_oracle line format (mir/core/tools/float_oracle.c):
// "op format mode a b c aux result flags", formats h s d q x (binary16,
// binary32, binary64, binary128, x87), flags as number.hpp's bits in hex
// (invalid 01, divide by zero 02, overflow 04, underflow 08, inexact 10).

#include "number_vectors.hpp"

namespace mir::core {

namespace {

// Sources named in the table.
#define SQRT_MIDPOINT "sqrt(m(m+1)) = m + 1/2 - 1/(8m) + O(m^-3) for m = 2^p - 1: the root lies within 2^-(p+2) ulp below a midpoint, the hardest kind of case for square root (no root of a p-bit value is a midpoint; Muller et al., Handbook of Floating-Point Arithmetic, 2nd ed., 2018, on exclusion of midpoints for sqrt); x = m * 2^p is representable; expected values by that expansion"
#define DOUBLE_ROUNDING "Double rounding through x87 extended precision (Goldberg, What every computer scientist should know about floating-point arithmetic, 1991; Monniaux, The pitfalls of verifying floating-point computations, 2008, section 3.1): 1 + (2^-53 + 2^-105) is above the binary64 midpoint, but rounds in extended precision to the midpoint 1 + 2^-53, which then rounds to even"
#define TININESS "IEEE 754-2019, 7.5: (1 + 2^-27) * (1 - 2^-27) * 2^-1022 = (1 - 2^-54) * 2^-1022 rounds to 53 bits with unbounded exponent to 2^-1022 (a tie broken to even, upward) so it is tiny only before rounding; on the subnormal grid it rounds to 2^-1022 (nearest, upward) or to 2^-1022 - 2^-1074 (toward zero, downward), inexact either way"
#define TWO_PRODUCT "Error-free product by fma (Muller et al., Handbook of Floating-Point Arithmetic, 2nd ed., 2018, 2MultFMA): x = 1 + 2^-52, x * x = 1 + 2^-51 + 2^-104, so fma(x, x, -RN(x * x)) = 2^-104 exactly"
#define OVERFLOW_THRESHOLD "IEEE 754-2019, 7.4: overflow when the result rounded with unbounded exponent exceeds the largest finite value; (2 - 2^-24) * 2^127 is the binary32 midpoint between the largest finite value and 2^128"
#define DEFAULT_NAN "Default NaN: x86 QNaN floating-point indefinite, sign 1 (Intel SDM vol. 1, 4.8.3.7); AArch64 FPDefaultNaN, sign 0 (Arm ARM, shared pseudocode FPDefaultNaN)"
#define NAN_CHOICE "NaN operand choice: x86 SSE returns the first source operand, quieted (Intel SDM vol. 1, table 4-7); AArch64 returns the first signaling NaN, quieted (Arm ARM, FPProcessNaNs)"
#define NAN_PAYLOAD "NaN conversion keeps the payload's high-order bits and sets the quiet bit (Intel SDM vol. 1, 4.8.3.5, CVTSD2SS; Arm ARM FPConvertNaN)"
#define INTEGER_CONVERSION "Out-of-range and NaN conversion to int32: x86 gives the integer indefinite 0x80000000 (Intel SDM vol. 2, CVTSD2SI); AArch64 saturates and gives 0 for NaN (Arm ARM, FPToFixed); both raise invalid only. 2^31 - 1/2 rounds to nearest even 2^31, which is out of range"
#define REMAINDER "IEEE 754-2019, 5.3.1: remainder(x, y) = x - n*y, n nearest x/y, ties to even; 5/2 = 2.5 gives n = 2, 7/2 = 3.5 gives n = 4, 3/2 gives n = 2; a zero result has the sign of x"
#define INVALID_ENCODING "x87 unnormal operand: invalid operation, result the QNaN floating-point indefinite (Intel SDM vol. 1, 8.2.2, unsupported formats)"
#define X87_NAN_CHOICE "x87 NaN choice (Intel SDM vol. 1, table 4-7): of two quiet NaNs the larger significand; a quiet NaN over a signaling one, which still raises invalid"
#define FMA_INF_ZERO "fma(0, inf, qNaN): AArch64 FPMulAdd gives the default NaN and raises invalid (Arm ARM shared pseudocode); x86 VFMADD213 propagates the quiet addend and raises invalid (to be confirmed by the oracle)"
#define SIGNED_ZERO "IEEE 754-2019, 6.3: an exact zero sum of operands of opposite signs is +0 in every mode but roundTowardNegative, where it is -0"
#define ROUND_INTEGRAL "IEEE 754-2019, 5.9: roundToIntegralTiesToEven(2.5) = 2, roundToIntegralTiesToAway(2.5) = 3, roundToIntegralTowardPositive(-0.5) = -0; roundToIntegralExact raises inexact, the others do not"

const NumberVector vectors[] = {
    // Square root within a hair of a midpoint, every format.
    {SQRT_MIDPOINT, 3, "sqrt d ne 468fffffffffffff - - - 433fffffffffffff 10"},
    {SQRT_MIDPOINT, 3, "sqrt d na 468fffffffffffff - - - 433fffffffffffff 10"},
    {SQRT_MIDPOINT, 3, "sqrt d tz 468fffffffffffff - - - 433fffffffffffff 10"},
    {SQRT_MIDPOINT, 3, "sqrt d dn 468fffffffffffff - - - 433fffffffffffff 10"},
    {SQRT_MIDPOINT, 3, "sqrt d up 468fffffffffffff - - - 4340000000000000 10"},
    {SQRT_MIDPOINT, 3, "sqrt s ne 577fffff - - - 4b7fffff 10"},
    {SQRT_MIDPOINT, 3, "sqrt s up 577fffff - - - 4b800000 10"},
    {SQRT_MIDPOINT, 3, "sqrt h ne 7bff - - - 5bff 10"},
    {SQRT_MIDPOINT, 3, "sqrt h up 7bff - - - 5c00 10"},
    {SQRT_MIDPOINT, 3, "sqrt q ne 40e0ffffffffffffffffffffffffffff - - - 406fffffffffffffffffffffffffffff 10"},
    {SQRT_MIDPOINT, 3, "sqrt q up 40e0ffffffffffffffffffffffffffff - - - 40700000000000000000000000000000 10"},
    {SQRT_MIDPOINT, 3, "sqrt x ne 407effffffffffffffff - - - 403effffffffffffffff 10"},
    {SQRT_MIDPOINT, 3, "sqrt x up 407effffffffffffffff - - - 403f8000000000000000 10"},

    // Double rounding between binary64 and x87.
    {DOUBLE_ROUNDING, 3, "add d ne 3ff0000000000000 3ca0000000000001 - - 3ff0000000000001 10"},
    {DOUBLE_ROUNDING, 3, "add d tz 3ff0000000000000 3ca0000000000001 - - 3ff0000000000000 10"},
    {DOUBLE_ROUNDING, 3, "add x ne 3fff8000000000000000 3fca8000000000000800 - - 3fff8000000000000400 10"},
    {DOUBLE_ROUNDING, 3, "add x up 3fff8000000000000000 3fca8000000000000800 - - 3fff8000000000000401 10"},
    {DOUBLE_ROUNDING, 3, "cvt x ne 3fff8000000000000400 - - d 3ff0000000000000 10"},
    {DOUBLE_ROUNDING, 3, "cvt x ne 3fff8000000000000401 - - d 3ff0000000000001 10"},

    // Tininess before and after rounding.
    {TININESS, 1, "mul d ne 3ff0000002000000 000ffffffe000000 - - 0010000000000000 10"},
    {TININESS, 2, "mul d ne 3ff0000002000000 000ffffffe000000 - - 0010000000000000 18"},
    {TININESS, 1, "mul d up 3ff0000002000000 000ffffffe000000 - - 0010000000000000 10"},
    {TININESS, 2, "mul d up 3ff0000002000000 000ffffffe000000 - - 0010000000000000 18"},
    {TININESS, 3, "mul d tz 3ff0000002000000 000ffffffe000000 - - 000fffffffffffff 18"},
    {TININESS, 3, "mul d dn 3ff0000002000000 000ffffffe000000 - - 000fffffffffffff 18"},

    // fma: one rounding.
    {TWO_PRODUCT, 3, "mul d ne 3ff0000000000001 3ff0000000000001 - - 3ff0000000000002 10"},
    {TWO_PRODUCT, 3, "fma d ne 3ff0000000000001 3ff0000000000001 bff0000000000002 - 3970000000000000 00"},
    {TWO_PRODUCT, 3, "fma d dn 3ff0000000000001 3ff0000000000001 bff0000000000002 - 3970000000000000 00"},

    // The binary32 overflow threshold from binary64.
    {OVERFLOW_THRESHOLD, 3, "cvt d ne 47effffff0000000 - - s 7f800000 14"},
    {OVERFLOW_THRESHOLD, 3, "cvt d na 47effffff0000000 - - s 7f800000 14"},
    {OVERFLOW_THRESHOLD, 3, "cvt d tz 47effffff0000000 - - s 7f7fffff 10"},
    {OVERFLOW_THRESHOLD, 3, "cvt d dn 47effffff0000000 - - s 7f7fffff 10"},
    {OVERFLOW_THRESHOLD, 3, "cvt d up 47effffff0000000 - - s 7f800000 14"},
    {OVERFLOW_THRESHOLD, 3, "cvt d ne 47efffffefffffff - - s 7f7fffff 10"},
    {OVERFLOW_THRESHOLD, 3, "cvt d up 47efffffefffffff - - s 7f800000 14"},

    // Default NaN, NaN choice, payload conversion.
    {DEFAULT_NAN, 1, "sub d ne 7ff0000000000000 7ff0000000000000 - - fff8000000000000 01"},
    {DEFAULT_NAN, 2, "sub d ne 7ff0000000000000 7ff0000000000000 - - 7ff8000000000000 01"},
    {DEFAULT_NAN, 1, "mul s ne 7f800000 00000000 - - ffc00000 01"},
    {DEFAULT_NAN, 2, "mul s ne 7f800000 00000000 - - 7fc00000 01"},
    {NAN_CHOICE, 1, "add d ne 7ff8000000000001 7ff0000000000002 - - 7ff8000000000001 01"},
    {NAN_CHOICE, 2, "add d ne 7ff8000000000001 7ff0000000000002 - - 7ff8000000000002 01"},
    {NAN_PAYLOAD, 3, "cvt d ne 7ff8000020000000 - - s 7fc00001 00"},
    {NAN_PAYLOAD, 3, "cvt s ne 7f800001 - - d 7ff8000020000000 01"},

    // Float to int32 at and beyond the range.
    {INTEGER_CONVERSION, 1, "toint d tz 7ff8000000000000 - - s32 80000000 01"},
    {INTEGER_CONVERSION, 2, "toint d tz 7ff8000000000000 - - s32 00000000 01"},
    {INTEGER_CONVERSION, 1, "toint d tz 41e0000000000000 - - s32 80000000 01"},
    {INTEGER_CONVERSION, 2, "toint d tz 41e0000000000000 - - s32 7fffffff 01"},
    {INTEGER_CONVERSION, 3, "toint d tz c1e0000000000000 - - s32 80000000 00"},
    {INTEGER_CONVERSION, 3, "toint d tz c1e0000000200000 - - s32 80000000 01"},
    {INTEGER_CONVERSION, 3, "toint d tz 41dfffffffe00000 - - s32 7fffffff 10"},
    {INTEGER_CONVERSION, 1, "toint d ne 41dfffffffe00000 - - s32 80000000 01"},
    {INTEGER_CONVERSION, 2, "toint d ne 41dfffffffe00000 - - s32 7fffffff 01"},

    // Remainder.
    {REMAINDER, 3, "rem d ne 4014000000000000 4000000000000000 - - 3ff0000000000000 00"},
    {REMAINDER, 3, "rem d ne 401c000000000000 4000000000000000 - - bff0000000000000 00"},
    {REMAINDER, 3, "rem d ne 4008000000000000 4000000000000000 - - bff0000000000000 00"},
    {REMAINDER, 3, "rem d ne c014000000000000 4000000000000000 - - bff0000000000000 00"},
    {REMAINDER, 3, "rem d ne 4010000000000000 4000000000000000 - - 0000000000000000 00"},
    {REMAINDER, 3, "rem d ne c010000000000000 4000000000000000 - - 8000000000000000 00"},

    // x87 invalid encodings.
    {INVALID_ENCODING, 1, "add x ne 3fff0000000000000001 3fff8000000000000000 - - ffffc000000000000000 01"},
    {X87_NAN_CHOICE, 1, "add x ne 7fffc000000000000001 7fffc000000000000002 - - 7fffc000000000000002 00"},
    {X87_NAN_CHOICE, 1, "add x ne 7fffc000000000000002 7fffc000000000000001 - - 7fffc000000000000002 00"},
    {X87_NAN_CHOICE, 1, "add x ne 7fffa000000000000000 7fffc000000000000000 - - 7fffc000000000000000 01"},
    {FMA_INF_ZERO, 2, "fma d ne 0000000000000000 7ff0000000000000 7ff8000000000001 - 7ff8000000000000 01"},
    {FMA_INF_ZERO, 1, "fma d ne 0000000000000000 7ff0000000000000 7ff8000000000001 - 7ff8000000000001 01"},

    // Signed zeros of exact cancellation.
    {SIGNED_ZERO, 3, "add d ne 3ff0000000000000 bff0000000000000 - - 0000000000000000 00"},
    {SIGNED_ZERO, 3, "add d dn 3ff0000000000000 bff0000000000000 - - 8000000000000000 00"},
    {SIGNED_ZERO, 3, "add d dn 0000000000000000 8000000000000000 - - 8000000000000000 00"},
    {SIGNED_ZERO, 3, "add d up 0000000000000000 8000000000000000 - - 0000000000000000 00"},

    // Rounding to integral.
    {ROUND_INTEGRAL, 3, "rint d ne 4004000000000000 - - - 4000000000000000 00"},
    {ROUND_INTEGRAL, 3, "rintx d ne 4004000000000000 - - - 4000000000000000 10"},
    {ROUND_INTEGRAL, 3, "rint d na 4004000000000000 - - - 4008000000000000 00"},
    {ROUND_INTEGRAL, 3, "rint d up bfe0000000000000 - - - 8000000000000000 00"},
};

#undef SQRT_MIDPOINT
#undef DOUBLE_ROUNDING
#undef TININESS
#undef TWO_PRODUCT
#undef OVERFLOW_THRESHOLD
#undef DEFAULT_NAN
#undef NAN_CHOICE
#undef NAN_PAYLOAD
#undef INTEGER_CONVERSION
#undef REMAINDER
#undef INVALID_ENCODING
#undef X87_NAN_CHOICE
#undef FMA_INF_ZERO
#undef SIGNED_ZERO
#undef ROUND_INTEGRAL

} // namespace

extern const Span<const NumberVector> number_vectors = {vectors, sizeof(vectors) / sizeof(vectors[0])};

} // namespace mir::core
