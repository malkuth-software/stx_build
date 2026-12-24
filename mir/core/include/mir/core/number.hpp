#pragma once

// MIR.Core module 8, `number`, first half: two's-complement integers of any
// width from 1 to 128 bits, unsigned 128-bit division, and IEEE 754
// arithmetic in software for binary16, binary32, binary64, binary128 and the
// x87 80-bit extended format, on integer representations only. This is what
// MIR's constant evaluator and optimizer fold with: every result is the bit
// pattern the target's hardware produces in its default environment, under
// the rules record of that target. Every function is a pure function of its
// arguments: no state, no allocation, no host floating-point type, the same
// result on every host.
//
// Preconditions, which trap (Fault::invariant) when broken: a FixedInt has a
// width in 1..128 and canonical bits; a Float has a format of the
// enumeration and no bits above its format's width; the operands of one
// operation share a width (FixedInt) or a format (Float). External input
// never reaches these: it is validated where it is parsed.

#include "mir/core/base.hpp"

namespace mir::core {

// ---- Fixed-width integers ---------------------------------------------------

// How a FixedInt's bits are read where the operation depends on it.
enum class Interpret : u8 { as_unsigned, as_signed };

// A two's-complement value of `width` bits (1..128) stored in the low bits of `bits`; the bits
// above `width` are always zero (canonical form), so equal values have equal records.
// Under as_signed the value is bits - 2^width when bit width-1 is set.
struct FixedInt {
    u128 bits;
    u32 width;
};
// The low `width` bits of the value's two's-complement representation.
[[nodiscard]] FixedInt fixed_from_u64(u64 value, u32 width);     // truncating
[[nodiscard]] FixedInt fixed_from_i64(i64 value, u32 width);     // truncating
[[nodiscard]] FixedInt fixed_from_u128(u128 value, u32 width);   // truncating
[[nodiscard]] i64 fixed_to_i64(FixedInt value);   // sign-extended from width; width <= 64
[[nodiscard]] u64 fixed_to_u64(FixedInt value);   // width <= 64
[[nodiscard]] FixedInt fixed_zero(u32 width);
// Unsigned: 0 and 2^width - 1. Signed: -2^(width-1) and 2^(width-1) - 1 (width 1: -1 and 0).
[[nodiscard]] FixedInt fixed_minimum(u32 width, Interpret interpret);
[[nodiscard]] FixedInt fixed_maximum(u32 width, Interpret interpret);

// Wrapping operations: operands of equal width (trap otherwise).
// Each result is the mathematical result reduced modulo 2^width, which is
// the same bit pattern under either interpretation.
[[nodiscard]] FixedInt fixed_add(FixedInt a, FixedInt b);
[[nodiscard]] FixedInt fixed_sub(FixedInt a, FixedInt b);
[[nodiscard]] FixedInt fixed_mul(FixedInt a, FixedInt b);
[[nodiscard]] FixedInt fixed_negate(FixedInt a);
[[nodiscard]] FixedInt fixed_and(FixedInt a, FixedInt b);
[[nodiscard]] FixedInt fixed_or(FixedInt a, FixedInt b);
[[nodiscard]] FixedInt fixed_xor(FixedInt a, FixedInt b);
[[nodiscard]] FixedInt fixed_not(FixedInt a);

// The wrapped value and whether the mathematical result was outside the type under
// `interpret`; both are outputs (the value is the target's wrapped result).
struct FixedOverflow { FixedInt value; bool overflow; };
[[nodiscard]] FixedOverflow fixed_add_overflow(FixedInt a, FixedInt b, Interpret interpret);
[[nodiscard]] FixedOverflow fixed_sub_overflow(FixedInt a, FixedInt b, Interpret interpret);
[[nodiscard]] FixedOverflow fixed_mul_overflow(FixedInt a, FixedInt b, Interpret interpret);

// Truncating division and its remainder (the remainder takes the dividend's sign).
// `invalid` for a zero divisor; `limit` for the signed minimum divided by -1 (value then holds
// the wrapped result, the minimum, and the remainder 0).
// On `invalid` the value is fixed_zero(width). Operands of equal width.
[[nodiscard]] Result<FixedInt> fixed_divide(FixedInt a, FixedInt b, Interpret interpret);
[[nodiscard]] Result<FixedInt> fixed_remainder(FixedInt a, FixedInt b, Interpret interpret);

// Shift counts at or above the width are `invalid` (C and C++ leave them undefined; the caller decides).
// On `invalid` the value is fixed_zero(a.width). Bits shifted out are lost;
// a left shift fills with zeros.
[[nodiscard]] Result<FixedInt> fixed_shift_left(FixedInt a, u32 count);
[[nodiscard]] Result<FixedInt> fixed_shift_right(FixedInt a, u32 count, Interpret interpret);  // logical or arithmetic
// -1, 0 or 1 by the values under `interpret`. Operands of equal width.
[[nodiscard]] i32 fixed_compare(FixedInt a, FixedInt b, Interpret interpret);
// Zero extension (as_unsigned) or sign extension (as_signed) to `width`, at most 128.
[[nodiscard]] FixedInt fixed_extend(FixedInt a, u32 width, Interpret interpret);   // width >= a.width
// The low `width` bits, at least 1.
[[nodiscard]] FixedInt fixed_truncate(FixedInt a, u32 width);                       // width <= a.width
// Counted within the width: zero has `width` leading zeros.
[[nodiscard]] u32 fixed_leading_zeros(FixedInt a);
[[nodiscard]] u32 fixed_trailing_zeros(FixedInt a);   // width for zero
[[nodiscard]] u32 fixed_population(FixedInt a);

// Unsigned 128-bit quotient and remainder by Knuth's algorithm D (
// on 64-bit digits, or Möller–Granlund division by an invariant): the one place in MIR that
// divides u128. `divisor` nonzero (trap otherwise).
// The digits are 32-bit halves inside the 128-by-64 step (Hacker's Delight,
// 2nd ed., figure 9-3), and a 128-by-128 division reduces to one such step
// with a single correction (ibid., section 9-5).
struct U128Division { u128 quotient; u128 remainder; };
[[nodiscard]] U128Division divide_u128(u128 dividend, u128 divisor);

// ---- IEEE 754 arithmetic ----------------------------------------------------

enum class FloatFormat : u8 { binary16, binary32, binary64, binary128, x87_extended };
// A value in its format's interchange encoding, right-aligned in `bits` (x87: the 80-bit
// memory form with the explicit integer bit); bits above the format's width are zero.
struct Float {
    u128 bits;
    FloatFormat format;
};
// nearest_even and nearest_away are roundTiesToEven and roundTiesToAway;
// toward_zero, upward and downward are roundTowardZero, roundTowardPositive
// and roundTowardNegative (IEEE 754-2019, 4.3).
enum class Rounding : u8 { nearest_even, toward_zero, upward, downward, nearest_away };

// Exception flags, IEEE 754 section 7, as bits.
// The bit order is that of AArch64's FPSR cumulative flags and of x86's
// MXCSR without its denormal flag. Results never raise anything else.
struct FloatFlags { u8 bits; };
inline constexpr u8 float_invalid = 1;
inline constexpr u8 float_divide_by_zero = 2;
inline constexpr u8 float_overflow = 4;
inline constexpr u8 float_underflow = 8;
inline constexpr u8 float_inexact = 16;

// Tininess: before_rounding when the exact nonzero result is below 2^emin in
// magnitude; after_rounding when it would be below 2^emin after rounding to
// the format's precision with an unbounded exponent. Underflow is raised
// only when the result is tiny and inexact (IEEE 754-2019, 7.5).
enum class Tininess : u8 { before_rounding, after_rounding };
// Which NaN a result takes when an operand is a NaN. The chosen NaN keeps
// its sign and payload and is quieted by setting the quiet bit (the most
// significant fraction bit); across formats the payload keeps its
// high-order bits, truncated at the low end when narrowing and extended
// with zeros at the low end when widening. Any signaling NaN operand raises
// `invalid`.
enum class NanPropagation : u8 {
    first_nan_operand,  // the first NaN operand in operand order, quieted (x86 SSE and AVX)
    signaling_first,    // the first signaling NaN, quieted, else the first quiet NaN (AArch64, FPCR.DN = 0)
    default_nan,        // always the default NaN (AArch64, FPCR.DN = 1)
};
// The sign of the default NaN; its exponent is all ones and its fraction
// is the quiet bit alone (x87: integer bit and quiet bit).
enum class NanSign : u8 { positive, negative };
// fma(0, inf, qNaN) and fma(inf, 0, qNaN): whether `invalid` is raised; the result is a NaN by
// the propagation rule either way.
enum class FmaInfZeroNan : u8 { raise_invalid, quiet };
// The integer a float-to-integer conversion gives when the value is NaN or out of range.
enum class IntegerOverflow : u8 {
    indefinite,  // x86: the most negative value of a signed width (unsigned: decided by the caller's lowering; return all ones)
    saturate,    // AArch64: the nearest representable value; NaN gives 0
};
struct FloatRules {
    Tininess tininess;
    NanPropagation propagation;
    NanSign default_nan_sign;
    FmaInfZeroNan fma_inf_zero_nan;
    IntegerOverflow integer_overflow;
};
// The default environments of the two targets. Every field here is a claim about hardware
// that the oracle test of this piece must confirm; say in the report which you have not.
extern const FloatRules float_rules_x86_64;   // after_rounding, first_nan_operand, negative, raise_invalid, indefinite
extern const FloatRules float_rules_aarch64;  // before_rounding, signaling_first, positive, raise_invalid, saturate

// The correctly rounded result in the operands' format and the flags the
// operation raised. An x87 operand that is an invalid encoding (unnormal,
// pseudo-NaN, pseudo-infinity) gives the default NaN and `invalid`; a
// pseudo-denormal is read as the value it denotes, as the 387 and later do.
// Every result is encoded canonically: x87 results never are invalid
// encodings or pseudo-denormals.
struct FloatResult { Float value; FloatFlags flags; };

// a + b, a - b, a * b, a / b. NaN operands are considered in the order a, b.
// An exact zero sum of operands of opposite signs is +0, -0 under downward.
// A nonzero finite divided by zero is the signed infinity with
// `divide_by_zero`; inf - inf, 0 * inf, 0 / 0 and inf / inf are `invalid`.
[[nodiscard]] FloatResult float_add(Float a, Float b, Rounding rounding, const FloatRules& rules);
[[nodiscard]] FloatResult float_sub(Float a, Float b, Rounding rounding, const FloatRules& rules);
[[nodiscard]] FloatResult float_mul(Float a, Float b, Rounding rounding, const FloatRules& rules);
[[nodiscard]] FloatResult float_div(Float a, Float b, Rounding rounding, const FloatRules& rules);
// The exact a * b + c, rounded once. NaN operands are considered in the
// order a, b, c under first_nan_operand (x86 VFMADD213 with a in the
// destination) and c, a, b under signaling_first (AArch64 FMADD, whose
// addend is the first operand of FPProcessNaNs3). An exact zero result is
// signed as the sum of a signed zero product and c would be.
[[nodiscard]] FloatResult float_fma(Float a, Float b, Float c, Rounding rounding, const FloatRules& rules);  // a * b + c, one rounding
// sqrt(-0) is -0; any other negative operand is `invalid`.
[[nodiscard]] FloatResult float_sqrt(Float a, Rounding rounding, const FloatRules& rules);
// a - n * b with n the integer nearest a / b, ties to even; exact, so no
// rounding mode. A zero result has the sign of a. Infinite a or zero b is
// `invalid`; finite a with infinite b is a.
[[nodiscard]] FloatResult float_remainder(Float a, Float b, const FloatRules& rules);  // IEEE remainder, exact
// `a` in format `to`, rounded; any pair of formats.
[[nodiscard]] FloatResult float_convert(Float a, FloatFormat to, Rounding rounding, const FloatRules& rules);
// `a` rounded to an integral value in its own format; `inexact` is raised
// for a changed value only when `raise_inexact` (roundToIntegralExact).
// Infinities and zeros are unchanged; a value rounded to zero keeps a's sign.
[[nodiscard]] FloatResult float_round_to_integral(Float a, Rounding rounding, const FloatRules& rules, bool raise_inexact);

// The order of two values of one format: -0 equals +0; a NaN or an x87
// invalid encoding is unordered with everything. The two comparisons differ
// only in which unordered operands raise `invalid` (an invalid encoding
// always does).
enum class FloatOrder : u8 { less, equal, greater, unordered };
struct FloatComparison { FloatOrder order; FloatFlags flags; };
[[nodiscard]] FloatComparison float_compare_quiet(Float a, Float b);      // invalid only for a signaling NaN
[[nodiscard]] FloatComparison float_compare_signaling(Float a, Float b);  // invalid for any NaN

// `a` rounded to an integer by `rounding`, then range-checked against
// `width` (1..128) bits under `interpret`. Out of range, infinite or NaN:
// `invalid` alone and the rules' integer (indefinite: the signed minimum or,
// unsigned, all ones; saturate: the nearest bound, 0 for NaN). In range and
// inexact: `inexact`. C's conversion is `toward_zero`; the caller chooses.
struct FloatToFixed { FixedInt value; FloatFlags flags; };
[[nodiscard]] FloatToFixed float_to_fixed(Float a, u32 width, Interpret interpret, Rounding rounding, const FloatRules& rules);
// The integer `a` read under `interpret`, rounded into format `to`; zero
// gives +0.
[[nodiscard]] FloatResult fixed_to_float(FixedInt a, Interpret interpret, FloatFormat to, Rounding rounding, const FloatRules& rules);

enum class FloatClass : u8 { signaling_nan, quiet_nan, negative_infinity, negative_normal, negative_subnormal,
                             negative_zero, positive_zero, positive_subnormal, positive_normal, positive_infinity,
                             invalid_encoding };   // x87 pseudo-denormals, unnormals, pseudo-NaNs and pseudo-infinities
[[nodiscard]] FloatClass float_class(Float a);
// The rules' default NaN in `format`: sign by rules.default_nan_sign,
// exponent all ones, fraction the quiet bit alone (x87: with the integer bit).
[[nodiscard]] Float float_default_nan(FloatFormat format, const FloatRules& rules);

} // namespace mir::core
