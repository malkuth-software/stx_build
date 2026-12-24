#pragma once

// MIR.Core module 8, `number`: two's-complement integers of any width from 1
// to 128 bits, unsigned 128-bit division, unbounded integers in arena
// storage, IEEE 754 arithmetic in software for binary16, binary32, binary64,
// binary128 and the x87 80-bit extended format on integer representations
// only, and the conversion of floating values to and from text. This is what
// MIR's front end reads literals with and its constant evaluator and
// optimizer fold with: every result is the bit pattern the target's hardware
// produces in its default environment, under the rules record of that
// target. Every function is a pure function of its arguments and of the
// storage they borrow: no state, no host floating-point type, the same result
// on every host. Only BigInt and the text conversions take storage, from the
// arena they are given.
//
// Preconditions, which trap (Fault::invariant) when broken: a FixedInt has a
// width in 1..128 and canonical bits; a Float has a format of the
// enumeration and no bits above its format's width; the operands of one
// operation share a width (FixedInt) or a format (Float); a BigInt is
// canonical. External input never reaches these: it is validated where it is
// parsed.

#include "mir/core/base.hpp"
#include "mir/core/memory.hpp"
#include "mir/core/text.hpp"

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
    first_nan_operand,   // the first NaN operand in operand order, quieted (x86 SSE and AVX)
    signaling_first,     // the first signaling NaN, quieted, else the first quiet NaN (AArch64, FPCR.DN = 0)
    default_nan,         // always the default NaN (AArch64, FPCR.DN = 1)
    larger_significand,  // x87 (Intel SDM vol. 1, table 4-7): a quiet NaN over a signaling one; of two NaNs of one
                         // kind the larger significand, the positive one on equal significands; quieted
};
// The sign of the default NaN; its exponent is all ones and its fraction
// is the quiet bit alone (x87: integer bit and quiet bit).
enum class NanSign : u8 { positive, negative };
// fma(0, inf, qNaN) and fma(inf, 0, qNaN).
enum class FmaInfZeroNan : u8 {
    raise_invalid,              // `invalid`, and the NaN the propagation rule chooses (the quiet addend)
    quiet,                      // no flag, the NaN the propagation rule chooses
    raise_invalid_default_nan,  // `invalid` and the default NaN (AArch64 FPMulAdd)
};
// The order in which fma's NaN operands are considered.
enum class FmaNanOrder : u8 {
    abc,  // a, b, c: x86 VFMADD213 with a in the destination, as the oracle issues it
    cab,  // c, a, b: AArch64 FMADD, whose addend is the first operand of FPProcessNaNs3
};
// The integer a float-to-integer conversion gives when the value is NaN or out of range.
enum class IntegerOverflow : u8 {
    indefinite,  // x86: the most negative value of a signed width (unsigned: decided by the caller's lowering; return all ones)
    saturate,    // AArch64: the nearest representable value; NaN gives 0
};
// How arithmetic reads the x87 encodings that are not canonical. Unnormals
// (nonzero exponent, integer bit clear), pseudo-NaNs and pseudo-infinities
// (exponent all ones, integer bit clear) are invalid operands under both
// values: they give the default NaN and `invalid`, as the 387 and later do.
enum class X87Noncanonical : u8 {
    pseudo_denormal_value,  // a pseudo-denormal (exponent 0, integer bit set) is the value it denotes (387 and later)
    invalid_operand,        // a pseudo-denormal is an invalid operand too
};
struct FloatRules {
    Tininess tininess;
    NanPropagation propagation;      // every format but x87
    NanPropagation x87_propagation;  // x87_extended results
    NanSign default_nan_sign;
    FmaInfZeroNan fma_inf_zero_nan;
    FmaNanOrder fma_nan_order;
    IntegerOverflow int_conversion_overflow;
    X87Noncanonical x87_noncanonical;
};
// The default environments of the two targets. Every field here is a claim about hardware
// that the oracle test of this piece must confirm; say in the report which you have not.
// x86_64: after_rounding, first_nan_operand, larger_significand, negative,
// raise_invalid, abc, indefinite, pseudo_denormal_value.
// aarch64: before_rounding, signaling_first, (x87 unused: signaling_first),
// positive, raise_invalid_default_nan, cab, saturate, (x87 unused:
// pseudo_denormal_value).
extern const FloatRules float_rules_x86_64;
extern const FloatRules float_rules_aarch64;

// The correctly rounded result in the operands' format and the flags the
// operation raised. An x87 operand that is an invalid encoding under
// rules.x87_noncanonical gives the default NaN and `invalid`; under
// pseudo_denormal_value a pseudo-denormal is read as the value it denotes in
// arithmetic, as the 387 and later do, while float_class still reports it as
// invalid_encoding. Every result is encoded canonically: x87 results never
// are invalid encodings or pseudo-denormals.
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
// order rules.fma_nan_order gives. An exact zero result is signed as the sum
// of a signed zero product and c would be.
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
// The C and C++ functions are: trunc toward_zero, floor downward, ceil
// upward, round nearest_away, roundeven nearest_even, each with
// raise_inexact false; rint the current mode with raise_inexact true;
// nearbyint the current mode with raise_inexact false.
[[nodiscard]] FloatResult float_round_to_integral(Float a, Rounding rounding, const FloatRules& rules, bool raise_inexact);

// ---- Minimum, maximum, exponents, neighbours, signs, total order -------------

// IEEE 754-2008 minNum and maxNum (5.3.1): when exactly one operand is a
// quiet NaN the result is the other operand, with no flag; a signaling NaN
// operand raises `invalid` and the result is the NaN the propagation rule
// chooses; two quiet NaNs give the propagation rule's NaN. Of two numbers
// the lesser (greater), with -0 below +0 (as AArch64 FMINNM and FMAXNM).
[[nodiscard]] FloatResult float_min_num(Float a, Float b, const FloatRules& rules);
[[nodiscard]] FloatResult float_max_num(Float a, Float b, const FloatRules& rules);
// IEEE 754-2019 minimum and maximum (9.6): any NaN operand gives the NaN the
// propagation rule chooses (`invalid` only for a signaling NaN); of two
// numbers the lesser (greater), with -0 below +0.
[[nodiscard]] FloatResult float_minimum(Float a, Float b, const FloatRules& rules);
[[nodiscard]] FloatResult float_maximum(Float a, Float b, const FloatRules& rules);
// x86 MINSD/MINSS and MAXSD/MAXSS with a the first (destination) and b the
// second (source) operand: a when a < b (a > b), otherwise b, so b when
// either operand is a NaN and when both are zeros of either sign. Any NaN
// operand, quiet or signaling, raises `invalid` (the comparison signals);
// the returned operand is the encoding given, a signaling NaN included,
// never quieted. No other flag.
[[nodiscard]] FloatResult float_min_x86(Float a, Float b);
[[nodiscard]] FloatResult float_max_x86(Float a, Float b);
// scaleB (5.3.3): a * 2^n, rounded once, with overflow and underflow as
// rounding gives them. Zeros and infinities are unchanged; a NaN propagates.
[[nodiscard]] FloatResult float_scale_b(Float a, i32 n, Rounding rounding, const FloatRules& rules);
// logB (5.3.3) as a value of a's format: the exponent of a nonzero finite a,
// floor(log2 |a|), subnormals included, which every format represents
// exactly. logB(±0) is -inf with `divide_by_zero`; logB(±inf) is +inf; a NaN
// propagates; an x87 invalid encoding is `invalid` with the default NaN.
// The flags make this a FloatResult.
[[nodiscard]] FloatResult float_log_b(Float a, const FloatRules& rules);
// C's ilogb: floor(log2 |a|) for nonzero finite a, `ok`. Otherwise
// `invalid` with a named value, which the lowering of C maps to the
// target's own constant: float_ilogb_zero for ±0 (C's FP_ILOGB0),
// float_ilogb_nan for a NaN or an x87 invalid encoding (FP_ILOGBNAN),
// float_ilogb_infinity for ±inf (INT_MAX).
inline constexpr i32 float_ilogb_zero = -2147483647 - 1;
inline constexpr i32 float_ilogb_nan = -2147483647;
inline constexpr i32 float_ilogb_infinity = 2147483647;
[[nodiscard]] Result<i32> float_ilogb(Float a);
// nextUp and nextDown (5.3.1): the least value above (greatest below) a.
// nextUp(±0) is the smallest positive subnormal, nextUp(largest finite) is
// +inf, nextUp(-inf) is the most negative finite, nextUp(+inf) is +inf; and
// symmetrically. Quiet except for a signaling NaN (`invalid`); a NaN
// propagates; an x87 invalid encoding gives the default NaN and `invalid`.
[[nodiscard]] FloatResult float_next_up(Float a, const FloatRules& rules);
[[nodiscard]] FloatResult float_next_down(Float a, const FloatRules& rules);
// copySign, abs and negate (5.5.1): operations on the sign bit alone, for
// every encoding, NaNs included: a NaN's sign changes like any other, a
// signaling NaN stays signaling, no flag is raised.
[[nodiscard]] Float float_copy_sign(Float a, Float b);
[[nodiscard]] Float float_abs(Float a);
[[nodiscard]] Float float_negate(Float a);
// totalOrder (5.10) as -1, 0, 1: -qNaN < -sNaN < -inf < negative numbers <
// -0 < +0 < positive numbers < +inf < +sNaN < +qNaN, NaNs of one sign and
// kind ordered by payload, and 0 only for identical encodings. This is the
// order of the encodings read as sign and magnitude; x87 invalid encodings
// take their place in that order.
[[nodiscard]] i32 float_total_order(Float a, Float b);

// ---- Comparison, integers, classes -----------------------------------------

// The order of two values of one format: -0 equals +0; a NaN or an x87
// invalid encoding is unordered with everything. The two comparisons differ
// only in which unordered operands raise `invalid` (an invalid encoding
// always does). A pseudo-denormal compares as its value.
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

// ---- Unbounded integers -------------------------------------------------------

// Inputs that size a BigInt are bounded: a value needing more than big_limb_limit limbs is `limit`.
inline constexpr u32 big_limb_limit = 1u << 16;   // 4 Mibit

// Sign and magnitude; `limbs` are little-endian u64 digits in storage of the arena that produced the
// value, which owns it; a value stays valid until that arena is rewound past it. Canonical: no high
// zero limb; zero has count 0 and negative false.
// A zero's `limbs` may be null. A BigInt is a borrow: copying it copies the
// view, never the digits.
struct BigInt {
    const u64* limbs;
    u32 count;
    bool negative;
};
[[nodiscard]] BigInt big_zero();
// One or two limbs taken from `arena` (none for zero).
[[nodiscard]] BigInt big_from_u64(Arena& arena, u64 value);
[[nodiscard]] BigInt big_from_i64(Arena& arena, i64 value);
// The value of `value` read under `interpret`.
[[nodiscard]] BigInt big_from_fixed(Arena& arena, FixedInt value, Interpret interpret);
// Each operation writes a new value into `arena`; operands may be any values, including the same one.
// Operands may live in `arena` itself: results are written to fresh storage
// and operands are never modified. On `limit` nothing stays taken from the
// arena (it is rewound to where it was) and the value is zero.
[[nodiscard]] Result<BigInt> big_add(Arena& arena, BigInt a, BigInt b);
[[nodiscard]] Result<BigInt> big_sub(Arena& arena, BigInt a, BigInt b);
// Schoolbook multiplication, O(a.count * b.count).
[[nodiscard]] Result<BigInt> big_mul(Arena& arena, BigInt a, BigInt b);
struct BigDivision { BigInt quotient; BigInt remainder; };   // truncating; remainder takes the dividend's sign
// Knuth's algorithm D on 64-bit digits. On `invalid` both values are zero
// and nothing stays taken.
[[nodiscard]] Result<BigDivision> big_divide(Arena& arena, BigInt a, BigInt b);   // `invalid` for b == 0
// The magnitude shifted left, the sign kept; `limit` as above.
[[nodiscard]] Result<BigInt> big_shift_left(Arena& arena, BigInt a, u32 bits);
[[nodiscard]] BigInt big_shift_right(Arena& arena, BigInt a, u32 bits);       // magnitude shift; sign kept unless zero
// -1, 0, 1 by value, and by magnitude.
[[nodiscard]] i32 big_compare(BigInt a, BigInt b);
[[nodiscard]] i32 big_compare_magnitude(BigInt a, BigInt b);
// Decimal digits with an optional leading '-', digit separators as in text's parse_unsigned; `invalid`, `limit`.
// An ill-formed text is `invalid` whatever its length; `limit` when the
// value needs more than big_limb_limit limbs. "-0" is zero. On failure the
// value is zero and nothing stays taken.
[[nodiscard]] Result<BigInt> big_from_decimal(Arena& arena, Bytes text);
// Writes the decimal form; `scratch` holds intermediates and is rewound before return.
// "-" for a negative value, no leading zeros, "0" for zero; truncation as
// the Writer's rule. `scratch` may not be the arena holding `value` unless
// `value` was taken before the scratch's current position.
void big_to_decimal(BigInt value, Writer& out, Arena& scratch);

// ---- Floating values and text ---------------------------------------------------

// A floating literal's body without sign or suffix, as C and C++ spell it: decimal
// (digits [. digits] [e|E [+|-] digits], or . digits ...) or hexadecimal (0x|0X hexdigits [. hexdigits]
// p|P [+|-] digits; the binary exponent is required), digit separators ' between two digits. Anything
// else, including an empty significand, is `invalid`. The value is rounded once into `format` under
// `rounding`; flags report inexact, overflow (the result is infinity or the largest finite value as the
// rounding says) and underflow (tiny and inexact, tininess as the rules say).
// The text is checked whole before any arithmetic. Exponents of any
// length are read. `scratch` holds the exact method's intermediates and is
// rewound before return. On `invalid` the value is +0 in `format` with no
// flags.
[[nodiscard]] Result<FloatResult> float_parse(Bytes text, FloatFormat format, Rounding rounding, const FloatRules& rules, Arena& scratch);

// The shortest decimal significand that float_parse with nearest_even reads back to exactly `value`,
// written as [-]d[.ddd]e(+|-)x with at least two exponent digits (e+00); among shortest candidates the
// one nearest the exact value, ties to the even digit. Zero prints 0e+00 or -0e+00; infinities inf and
// -inf; NaNs nan or -nan followed by (0x<payload in lower-case hex, no leading zeros>) when the payload
// is not zero; signaling NaNs snan(...). x87 invalid encodings print as invalid(0x<all 80 bits>).
// The payload is the fraction below the quiet bit (x87: below the integer
// and quiet bits); a signaling NaN always has one. A negative signaling NaN
// prints -snan(...). The exponent is written with as many digits as it
// needs beyond two. `scratch` is rewound before return.
void float_print_shortest(Float value, Writer& out, Arena& scratch);
// Exactly `digits` (1..1000) significant digits in the same form, rounded from the exact value under
// `rounding`.
// The rounding sees the sign (upward rounds a negative value toward zero);
// a value rounding up to the next power of ten moves the exponent. Zero
// prints 0.000...e+00 with digits - 1 zeros after the point, as C's
// printf("%.*e") does; non-finite values print as float_print_shortest
// prints them. `digits` outside 1..1000 traps.
void float_print_digits(Float value, u32 digits, Rounding rounding, Writer& out, Arena& scratch);
// The exact hexadecimal form [-]0x1.hhhp(+|-)d with trailing zero digits dropped (no '.' when none);
// subnormals as 0x0.hhhp<emin>; x87 values by their explicit integer bit, 0x1. or 0x0.
// The fraction is written in ceil((p - 1) / 4) hex digits before trailing
// zeros are dropped, its bits left-aligned; the exponent is decimal with
// its sign. Zero prints 0x0p+0 or -0x0p+0; non-finite values as
// float_print_shortest prints them.
void float_print_hex(Float value, Writer& out);

} // namespace mir::core
