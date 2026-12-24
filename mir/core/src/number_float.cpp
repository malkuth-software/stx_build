// MIR.Core module 8, `number`: IEEE 754 arithmetic in software. See
// number.hpp for every contract.
//
// Every operand is decoded once into an unpacked form (sign, unbiased
// exponent, a significand left-normalized in a u128 with the integer bit
// explicit at bit 127, a kind); each operation computes the exact result, or
// its leading bits with a sticky bit folded into bit 0, with integer
// arithmetic; one routine, `round_pack`, rounds and encodes every finite
// result, parameterized by one table row per format. No operation switches
// on the format inside its arithmetic.

#include "mir/core/number.hpp"

#include "number_internal.hpp"

namespace mir::core {

// x87_propagation and x87_noncanonical are unused on AArch64, which has no
// x87 format; they are set to the target's own rule and to the 387 reading.
extern const FloatRules float_rules_x86_64 = {
    Tininess::after_rounding, NanPropagation::first_nan_operand, NanPropagation::larger_significand, NanSign::negative,
    FmaInfZeroNan::raise_invalid, FmaNanOrder::bac, IntegerOverflow::indefinite, X87Noncanonical::pseudo_denormal_value,
};

extern const FloatRules float_rules_aarch64 = {
    Tininess::before_rounding, NanPropagation::signaling_first, NanPropagation::signaling_first, NanSign::positive,
    FmaInfZeroNan::raise_invalid_default_nan, FmaNanOrder::cab, IntegerOverflow::saturate, X87Noncanonical::pseudo_denormal_value,
};

namespace number_internal {

constexpr u32 format_count = 5;

constexpr FormatParameters format_table[format_count] = {
    {11, 16, 10, 0x1F, 15, (u128{1} << 10) - 1, u128{1} << 10, 0},
    {24, 32, 23, 0xFF, 127, (u128{1} << 23) - 1, u128{1} << 23, 0},
    {53, 64, 52, 0x7FF, 1023, (u128{1} << 52) - 1, u128{1} << 52, 0},
    {113, 128, 112, 0x7FFF, 16383, (u128{1} << 112) - 1, u128{1} << 112, 0},
    {64, 80, 64, 0x7FFF, 16383, (u128{1} << 64) - 1, 0, u128{1} << 63},
};

static_assert(static_cast<u32>(FloatFormat::x87_extended) == 4, "format table order");

const FormatParameters& format_parameters(FloatFormat format) {
    u32 index = static_cast<u32>(format);
    require(index < format_count, MIR_SITE);
    return format_table[index];
}

} // namespace number_internal

namespace {

using number_internal::FormatParameters;
using number_internal::Kind;
using number_internal::Unpacked;
using number_internal::decode;
using number_internal::format_parameters;
using number_internal::round_pack;
using number_internal::format_count;

constexpr u128 all_ones = ~u128{0};
constexpr u128 top_bit = u128{1} << 127;

// ---- Format parameters ---------------------------------------------------------

void require_format(FloatFormat format) {
    u32 index = static_cast<u32>(format);
    require(index < format_count, MIR_SITE);
}

i32 minimum_exponent(const FormatParameters& f) {
    i32 emin = 1 - f.bias;
    return emin;
}

// ---- Wide integer helpers ------------------------------------------------------

u32 leading_zeros_128(u128 value) {
    u64 high = static_cast<u64>(value >> 64);
    if (high != 0) {
        return leading_zeros(high);
    }
    u32 count = 64 + leading_zeros(static_cast<u64>(value));
    return count;
}

// `value` shifted right by `count`, any count, with every bit shifted out
// OR-ed into bit 0.
u128 shift_right_jam(u128 value, u32 count) {
    if (count == 0) {
        return value;
    }
    if (count >= 128) {
        u128 sticky = value != 0 ? 1 : 0;
        return sticky;
    }
    u128 lost = value << (128 - count);
    u128 shifted = (value >> count) | (lost != 0 ? 1 : 0);
    return shifted;
}

// A 256-bit unsigned value.
struct U256 {
    u128 high;
    u128 low;
};

// The 256-bit product of two 128-bit values from four 64-by-64-to-128-bit
// products.
U256 multiply_128(u128 a, u128 b) {
    u128 a0 = static_cast<u64>(a);
    u128 a1 = static_cast<u64>(a >> 64);
    u128 b0 = static_cast<u64>(b);
    u128 b1 = static_cast<u64>(b >> 64);
    u128 p00 = a0 * b0;
    u128 p01 = a0 * b1;
    u128 p10 = a1 * b0;
    u128 p11 = a1 * b1;
    u128 middle = (p00 >> 64) + static_cast<u64>(p01) + static_cast<u64>(p10);
    U256 product = {};
    product.low = (middle << 64) | static_cast<u64>(p00);
    product.high = p11 + (p01 >> 64) + (p10 >> 64) + (middle >> 64);
    return product;
}

bool is_zero_256(U256 x) {
    bool zero = x.high == 0 && x.low == 0;
    return zero;
}

// -1, 0, 1.
i32 compare_256(U256 x, U256 y) {
    if (x.high != y.high) {
        if (x.high < y.high) {
            return -1;
        }
        return 1;
    }
    if (x.low != y.low) {
        if (x.low < y.low) {
            return -1;
        }
        return 1;
    }
    return 0;
}

U256 add_256(U256 x, U256 y) {
    U256 sum = {};
    sum.low = x.low + y.low;
    u128 carry = sum.low < x.low ? 1 : 0;
    sum.high = x.high + y.high + carry;
    return sum;
}

// x - y for x >= y.
U256 sub_256(U256 x, U256 y) {
    U256 difference = {};
    difference.low = x.low - y.low;
    u128 borrow = x.low < y.low ? 1 : 0;
    difference.high = x.high - y.high - borrow;
    return difference;
}

// count < 256.
U256 shift_left_256(U256 x, u32 count) {
    U256 shifted = {};
    if (count == 0) {
        return x;
    }
    if (count >= 128) {
        shifted.high = x.low << (count - 128);
        shifted.low = 0;
        return shifted;
    }
    shifted.high = (x.high << count) | (x.low >> (128 - count));
    shifted.low = x.low << count;
    return shifted;
}

// Any count; every bit shifted out is OR-ed into bit 0.
U256 shift_right_jam_256(U256 x, u32 count) {
    U256 shifted = {};
    if (count == 0) {
        return x;
    }
    if (count >= 256) {
        shifted.low = is_zero_256(x) ? 0 : 1;
        return shifted;
    }
    bool lost = false;
    if (count >= 128) {
        u32 inner = count - 128;
        if (inner == 0) {
            lost = x.low != 0;
            shifted.low = x.high;
        } else {
            lost = x.low != 0 || (x.high << (128 - inner)) != 0;
            shifted.low = x.high >> inner;
        }
        shifted.high = 0;
    } else {
        lost = (x.low << (128 - count)) != 0;
        shifted.low = (x.low >> count) | (x.high << (128 - count));
        shifted.high = x.high >> count;
    }
    if (lost) {
        shifted.low = shifted.low | 1;
    }
    return shifted;
}

u32 leading_zeros_256(U256 x) {
    if (x.high != 0) {
        return leading_zeros_128(x.high);
    }
    u32 count = 128 + leading_zeros_128(x.low);
    return count;
}

// ---- The unpacked form -----------------------------------------------------------

void require_float(Float a) {
    const FormatParameters& f = format_parameters(a.format);
    if (f.width < 128) {
        require((a.bits >> f.width) == 0, MIR_SITE);
    }
}

} // namespace

Unpacked number_internal::decode(Float a, X87Noncanonical noncanonical) {
    require_float(a);
    const FormatParameters& f = format_parameters(a.format);
    u32 p = f.precision;
    Unpacked u = {Kind::zero, false, false, 0, 0};
    u.negative = ((a.bits >> (f.width - 1)) & 1) != 0;
    u32 biased = static_cast<u32>(a.bits >> f.exponent_shift) & f.exponent_all_ones;
    u128 stored = a.bits & f.stored_mask;
    u128 fraction = stored & ((u128{1} << (p - 1)) - 1);
    bool explicit_integer = f.explicit_bit != 0;
    if (biased == f.exponent_all_ones) {
        if (explicit_integer && (stored & f.explicit_bit) == 0) {
            u.kind = Kind::invalid;
            return u;
        }
        if (fraction == 0) {
            u.kind = Kind::infinity;
            return u;
        }
        u.kind = Kind::nan;
        u.signaling = ((fraction >> (p - 2)) & 1) == 0;
        u.significand = fraction << (129 - p);
        return u;
    }
    if (explicit_integer && biased != 0 && (stored & f.explicit_bit) == 0) {
        u.kind = Kind::invalid; // unnormal
        return u;
    }
    bool pseudo_denormal = explicit_integer && biased == 0 && (stored & f.explicit_bit) != 0;
    if (pseudo_denormal && noncanonical == X87Noncanonical::invalid_operand) {
        u.kind = Kind::invalid;
        return u;
    }
    u128 integer = stored;
    if (biased != 0) {
        integer = integer | f.implicit_bit;
    }
    if (integer == 0) {
        return u;
    }
    // value = integer * 2^scale; a biased exponent of 0 scales as 1 does
    // (subnormals, and x87 pseudo-denormals, which denote the same value).
    i32 effective = biased == 0 ? 1 : static_cast<i32>(biased);
    i32 scale = effective - f.bias - static_cast<i32>(p - 1);
    u32 shift = leading_zeros_128(integer);
    u.kind = Kind::finite;
    u.significand = integer << shift;
    u.exponent = scale + 127 - static_cast<i32>(shift);
    return u;
}

namespace {

// ---- Encoding -----------------------------------------------------------------

u128 sign_bit(const FormatParameters& f, bool negative) {
    if (negative) {
        return u128{1} << (f.width - 1);
    }
    return 0;
}

Float make_float(FloatFormat format, u128 bits) {
    Float value = {bits, format};
    return value;
}

FloatFlags make_flags(u8 bits) {
    FloatFlags flags = {bits};
    return flags;
}

FloatResult make_result(Float value, u8 flags) {
    FloatResult result = {value, make_flags(flags)};
    return result;
}

Float zero_of(FloatFormat format, bool negative) {
    const FormatParameters& f = format_parameters(format);
    return make_float(format, sign_bit(f, negative));
}

Float infinity_of(FloatFormat format, bool negative) {
    const FormatParameters& f = format_parameters(format);
    u128 bits = sign_bit(f, negative) | (static_cast<u128>(f.exponent_all_ones) << f.exponent_shift) | f.explicit_bit;
    return make_float(format, bits);
}

Float largest_of(FloatFormat format, bool negative) {
    const FormatParameters& f = format_parameters(format);
    u128 bits = sign_bit(f, negative) | (static_cast<u128>(f.exponent_all_ones - 1) << f.exponent_shift) | f.stored_mask;
    return make_float(format, bits);
}

Float default_nan_of(FloatFormat format, const FloatRules& rules) {
    const FormatParameters& f = format_parameters(format);
    bool negative = rules.default_nan_sign == NanSign::negative;
    u128 quiet = u128{1} << (f.precision - 2);
    u128 bits = sign_bit(f, negative) | (static_cast<u128>(f.exponent_all_ones) << f.exponent_shift) | f.explicit_bit | quiet;
    return make_float(format, bits);
}

// The NaN `nan` in `format`, quieted, its payload's high-order bits kept.
Float quiet_nan_of(FloatFormat format, const Unpacked& nan) {
    const FormatParameters& f = format_parameters(format);
    u128 fraction = (nan.significand | top_bit) >> (129 - f.precision);
    u128 bits = sign_bit(f, nan.negative) | (static_cast<u128>(f.exponent_all_ones) << f.exponent_shift) | f.explicit_bit | fraction;
    return make_float(format, bits);
}

FloatResult invalid_result(FloatFormat format, const FloatRules& rules) {
    return make_result(default_nan_of(format, rules), float_invalid);
}

// ---- Rounding --------------------------------------------------------------------

// Whether the kept integer is incremented, given the first dropped bit
// (`guard`), whether any later dropped bit is set (`sticky`) and whether the
// kept integer is odd.
bool rounds_away(Rounding rounding, bool negative, bool guard, bool sticky, bool odd) {
    switch (rounding) {
    case Rounding::nearest_even:
        return guard && (sticky || odd);
    case Rounding::nearest_away:
        return guard;
    case Rounding::toward_zero:
        return false;
    case Rounding::upward:
        return !negative && (guard || sticky);
    case Rounding::downward:
        return negative && (guard || sticky);
    }
    trap(Fault::invariant, MIR_SITE);
}

bool overflows_to_infinity(Rounding rounding, bool negative) {
    switch (rounding) {
    case Rounding::nearest_even:
    case Rounding::nearest_away:
        return true;
    case Rounding::toward_zero:
        return false;
    case Rounding::upward:
        return !negative;
    case Rounding::downward:
        return negative;
    }
    trap(Fault::invariant, MIR_SITE);
}

struct RoundedInteger {
    u128 value;
    bool inexact;
};

// `significand` shifted right by `drop` bits (any count) and rounded by the
// mode as the magnitude of a value of sign `negative`. For drop >= 1 the
// result is below 2^127 + 1, so the increment never wraps.
RoundedInteger round_shift(u128 significand, u32 drop, bool negative, Rounding rounding) {
    u128 keep = 0;
    bool guard = false;
    bool sticky = false;
    if (drop == 0) {
        keep = significand;
    } else if (drop < 128) {
        keep = significand >> drop;
        guard = ((significand >> (drop - 1)) & 1) != 0;
        u128 below = significand & ((u128{1} << (drop - 1)) - 1);
        sticky = below != 0;
    } else if (drop == 128) {
        guard = (significand >> 127) != 0;
        sticky = (significand & (all_ones >> 1)) != 0;
    } else {
        sticky = significand != 0;
    }
    bool odd = (keep & 1) != 0;
    if (rounds_away(rounding, negative, guard, sticky, odd)) {
        keep += 1;
    }
    RoundedInteger rounded = {keep, guard || sticky};
    return rounded;
}

} // namespace

// The one rounding of every operation and of literal parsing (contract in
// number_internal.hpp). An exponent above emax + 1 overflows whatever the
// rounding does, so it is clamped there before the carry can add one.
FloatResult number_internal::round_pack(FloatFormat format, bool negative, i32 exponent, u128 significand, Rounding rounding,
                                        const FloatRules& rules) {
    const FormatParameters& f = format_parameters(format);
    require((significand & top_bit) != 0, MIR_SITE);
    u32 p = f.precision;
    i32 emin = minimum_exponent(f);
    i32 emax = f.bias;
    u8 flags = 0;
    u128 sign = sign_bit(f, negative);
    if (exponent >= emin) {
        RoundedInteger rounded = round_shift(significand, 128 - p, negative, rounding);
        u128 keep = rounded.value;
        i32 e = exponent > emax + 1 ? emax + 1 : exponent;
        if ((keep >> p) != 0) {
            keep = keep >> 1;
            e += 1;
        }
        if (e > emax) {
            flags = float_overflow | float_inexact;
            if (overflows_to_infinity(rounding, negative)) {
                return make_result(infinity_of(format, negative), flags);
            }
            return make_result(largest_of(format, negative), flags);
        }
        if (rounded.inexact) {
            flags = float_inexact;
        }
        u128 biased = static_cast<u128>(e + f.bias);
        u128 bits = sign | (biased << f.exponent_shift) | (keep & f.stored_mask);
        return make_result(make_float(format, bits), flags);
    }
    i64 below = static_cast<i64>(emin) - static_cast<i64>(exponent);
    u32 extra = below > 200 ? 200 : static_cast<u32>(below);
    RoundedInteger rounded = round_shift(significand, 128 - p + extra, negative, rounding);
    u128 keep = rounded.value;
    bool tiny = true;
    if (rules.tininess == Tininess::after_rounding && exponent == emin - 1) {
        RoundedInteger unbounded = round_shift(significand, 128 - p, negative, rounding);
        tiny = (unbounded.value >> p) == 0;
    }
    if (rounded.inexact) {
        flags = float_inexact;
        if (tiny) {
            flags = flags | float_underflow;
        }
    }
    // A subnormal rounded up to 2^emin carries into the integer bit: the
    // smallest normal, biased exponent 1.
    u128 biased = (keep >> (p - 1)) != 0 ? 1 : 0;
    u128 bits = sign | (biased << f.exponent_shift) | (keep & f.stored_mask);
    return make_result(make_float(format, bits), flags);
}

namespace {

// An operand re-encoded in its own format, exact.
FloatResult repack(FloatFormat format, const Unpacked& u, const FloatRules& rules) {
    if (u.kind == Kind::zero) {
        return make_result(zero_of(format, u.negative), 0);
    }
    if (u.kind == Kind::infinity) {
        return make_result(infinity_of(format, u.negative), 0);
    }
    return round_pack(format, u.negative, u.exponent, u.significand, Rounding::toward_zero, rules);
}

// The nonzero integer `magnitude` times 2^exponent, rounded into `format`.
FloatResult pack_integer(FloatFormat format, bool negative, u128 magnitude, i32 exponent, Rounding rounding, const FloatRules& rules) {
    u32 shift = leading_zeros_128(magnitude);
    u128 significand = magnitude << shift;
    i32 e = exponent + 127 - static_cast<i32>(shift);
    return round_pack(format, negative, e, significand, rounding, rules);
}

// ---- NaN operands ------------------------------------------------------------------

bool is_nan(const Unpacked& u) {
    return u.kind == Kind::nan;
}

bool is_signaling(const Unpacked& u) {
    return u.kind == Kind::nan && u.signaling;
}

// The propagation rule for results in `format`: x87 has its own.
NanPropagation propagation_for(FloatFormat format, const FloatRules& rules) {
    if (format == FloatFormat::x87_extended) {
        return rules.x87_propagation;
    }
    return rules.propagation;
}

// The x87 choice between two operands of which at least one is a NaN
// (Intel SDM vol. 1, table 4-7): a signaling NaN gives way to a quiet NaN;
// two NaNs of one kind give the one with the larger significand, the
// positive one on equal significands; a NaN beats a number.
const Unpacked* larger_nan(const Unpacked* x, const Unpacked* y) {
    bool x_nan = is_nan(*x);
    bool y_nan = is_nan(*y);
    if (!y_nan) {
        return x;
    }
    if (!x_nan) {
        return y;
    }
    if ((*x).signaling != (*y).signaling) {
        return (*x).signaling ? y : x;
    }
    if ((*x).significand != (*y).significand) {
        return (*x).significand > (*y).significand ? x : y;
    }
    if (!(*x).negative && (*y).negative) {
        return x;
    }
    return y;
}

// The result when at least one of `ordered` (the operands in the order of
// consideration) is a NaN: `invalid` for any signaling NaN, and the NaN the
// format's propagation rule chooses, quieted, in `format`.
FloatResult nan_result(Span<const Unpacked> ordered, FloatFormat format, const FloatRules& rules, u8 flags) {
    u8 raised = flags;
    const Unpacked* first_nan = nullptr;
    const Unpacked* first_signaling = nullptr;
    const Unpacked* larger = nullptr;
    for (usize i = 0; i < ordered.count; i += 1) {
        const Unpacked& u = ordered[i];
        if (is_signaling(u)) {
            raised = raised | float_invalid;
            if (first_signaling == nullptr) {
                first_signaling = &u;
            }
        }
        if (is_nan(u) && first_nan == nullptr) {
            first_nan = &u;
        }
        larger = larger == nullptr ? &u : larger_nan(larger, &u);
    }
    require(first_nan != nullptr, MIR_SITE);
    const Unpacked* chosen = nullptr;
    switch (propagation_for(format, rules)) {
    case NanPropagation::first_nan_operand:
        chosen = first_nan;
        break;
    case NanPropagation::signaling_first:
        chosen = first_signaling != nullptr ? first_signaling : first_nan;
        break;
    case NanPropagation::larger_significand:
        chosen = larger;
        break;
    case NanPropagation::default_nan:
        chosen = nullptr;
        break;
    default:
        trap(Fault::invariant, MIR_SITE);
    }
    if (chosen == nullptr) {
        return make_result(default_nan_of(format, rules), raised);
    }
    return make_result(quiet_nan_of(format, *chosen), raised);
}

FloatResult nan_result_1(const Unpacked& a, FloatFormat format, const FloatRules& rules) {
    Unpacked ordered[1] = {a};
    Span<const Unpacked> span = {ordered, 1};
    return nan_result(span, format, rules, 0);
}

FloatResult nan_result_2(const Unpacked& a, const Unpacked& b, FloatFormat format, const FloatRules& rules) {
    Unpacked ordered[2] = {a, b};
    Span<const Unpacked> span = {ordered, 2};
    return nan_result(span, format, rules, 0);
}

void require_same_format(Float a, Float b) {
    require(a.format == b.format, MIR_SITE);
}

// ---- Addition --------------------------------------------------------------------------

// a + b for decoded operands of `format` (b's sign already flipped for a
// subtraction). The larger magnitude is aligned with one bit of headroom
// for the carry; the smaller is shifted right with a sticky bit. When the
// exponents differ by 2 or more the result loses at most one leading bit, so
// the sticky bit stays far below the rounding position; when they differ by
// 0 or 1 the alignment is exact.
FloatResult add_unpacked(FloatFormat format, const Unpacked& a, const Unpacked& b, Rounding rounding, const FloatRules& rules) {
    if (a.kind == Kind::invalid || b.kind == Kind::invalid) {
        return invalid_result(format, rules);
    }
    if (is_nan(a) || is_nan(b)) {
        return nan_result_2(a, b, format, rules);
    }
    if (a.kind == Kind::infinity) {
        if (b.kind == Kind::infinity && b.negative != a.negative) {
            return invalid_result(format, rules);
        }
        return make_result(infinity_of(format, a.negative), 0);
    }
    if (b.kind == Kind::infinity) {
        return make_result(infinity_of(format, b.negative), 0);
    }
    if (a.kind == Kind::zero && b.kind == Kind::zero) {
        if (a.negative == b.negative) {
            return make_result(zero_of(format, a.negative), 0);
        }
        return make_result(zero_of(format, rounding == Rounding::downward), 0);
    }
    if (a.kind == Kind::zero) {
        return repack(format, b, rules);
    }
    if (b.kind == Kind::zero) {
        return repack(format, a, rules);
    }
    bool a_larger = a.exponent > b.exponent || (a.exponent == b.exponent && a.significand >= b.significand);
    const Unpacked& big = a_larger ? a : b;
    const Unpacked& small = a_larger ? b : a;
    u32 difference = static_cast<u32>(big.exponent - small.exponent);
    u128 x = big.significand >> 1;
    u128 y = shift_right_jam(small.significand >> 1, difference);
    u128 sum = 0;
    if (big.negative == small.negative) {
        sum = x + y;
    } else {
        sum = x - y;
        if (sum == 0) {
            return make_result(zero_of(format, rounding == Rounding::downward), 0);
        }
    }
    u32 shift = leading_zeros_128(sum);
    u128 significand = sum << shift;
    i32 exponent = big.exponent + 1 - static_cast<i32>(shift);
    return round_pack(format, big.negative, exponent, significand, rounding, rules);
}

// ---- Square root ---------------------------------------------------------------------

// The integer square root of `radicand`, which is below 2^(2 * pairs), by
// the digit-by-digit method, one bit of root per pair of radicand bits from
// the top; `exact` when the remainder is zero. The root is below 2^pairs
// and the remainder below 2 * root + 1, so neither leaves a u128 for
// pairs <= 120.
struct SquareRoot {
    u128 root;
    bool exact;
};

SquareRoot square_root_256(U256 radicand, u32 pairs) {
    u128 root = 0;
    u128 remainder = 0;
    u32 pair = pairs;
    while (pair > 0) {
        pair -= 1;
        u32 position = 2 * pair;
        u128 two = 0;
        if (position >= 128) {
            two = (radicand.high >> (position - 128)) & 3;
        } else {
            two = (radicand.low >> position) & 3;
        }
        remainder = (remainder << 2) | two;
        u128 trial = (root << 2) | 1;
        root = root << 1;
        if (remainder >= trial) {
            remainder -= trial;
            root = root | 1;
        }
    }
    SquareRoot result = {root, remainder == 0};
    return result;
}

} // namespace

// ---- Arithmetic --------------------------------------------------------------------------

FloatResult float_add(Float a, Float b, Rounding rounding, const FloatRules& rules) {
    require_same_format(a, b);
    Unpacked x = decode(a, rules.x87_noncanonical);
    Unpacked y = decode(b, rules.x87_noncanonical);
    return add_unpacked(a.format, x, y, rounding, rules);
}

// A NaN subtrahend keeps its sign: only numbers are negated.
FloatResult float_sub(Float a, Float b, Rounding rounding, const FloatRules& rules) {
    require_same_format(a, b);
    Unpacked x = decode(a, rules.x87_noncanonical);
    Unpacked y = decode(b, rules.x87_noncanonical);
    if (y.kind == Kind::zero || y.kind == Kind::finite || y.kind == Kind::infinity) {
        y.negative = !y.negative;
    }
    return add_unpacked(a.format, x, y, rounding, rules);
}

// The significands' 256-bit product has its top bit at 255 or 254; its high
// half is the result's significand (normalized by one bit at most) and its
// low half the sticky bit.
FloatResult float_mul(Float a, Float b, Rounding rounding, const FloatRules& rules) {
    require_same_format(a, b);
    FloatFormat format = a.format;
    Unpacked x = decode(a, rules.x87_noncanonical);
    Unpacked y = decode(b, rules.x87_noncanonical);
    if (x.kind == Kind::invalid || y.kind == Kind::invalid) {
        return invalid_result(format, rules);
    }
    if (is_nan(x) || is_nan(y)) {
        return nan_result_2(x, y, format, rules);
    }
    bool negative = x.negative != y.negative;
    bool x_infinite = x.kind == Kind::infinity;
    bool y_infinite = y.kind == Kind::infinity;
    bool x_zero = x.kind == Kind::zero;
    bool y_zero = y.kind == Kind::zero;
    if ((x_infinite && y_zero) || (x_zero && y_infinite)) {
        return invalid_result(format, rules);
    }
    if (x_infinite || y_infinite) {
        return make_result(infinity_of(format, negative), 0);
    }
    if (x_zero || y_zero) {
        return make_result(zero_of(format, negative), 0);
    }
    U256 product = multiply_128(x.significand, y.significand);
    u128 significand = product.high;
    u128 rest = product.low;
    i32 exponent = x.exponent + y.exponent + 1;
    if ((significand & top_bit) == 0) {
        significand = (significand << 1) | (rest >> 127);
        rest = rest << 1;
        exponent -= 1;
    }
    if (rest != 0) {
        significand = significand | 1;
    }
    return round_pack(format, negative, exponent, significand, rounding, rules);
}

// The significands as p-bit integers ma, mb, scaled so that 1 <= ma / mb < 2;
// p + 1 quotient bits and the remainder's sticky bit. Where ma * 2^p fits in
// 128 bits (p <= 63) one divide_u128 gives them; otherwise restoring long
// division, one quotient bit per step, on a remainder below 2 * mb.
FloatResult float_div(Float a, Float b, Rounding rounding, const FloatRules& rules) {
    require_same_format(a, b);
    FloatFormat format = a.format;
    const FormatParameters& f = format_parameters(format);
    Unpacked x = decode(a, rules.x87_noncanonical);
    Unpacked y = decode(b, rules.x87_noncanonical);
    if (x.kind == Kind::invalid || y.kind == Kind::invalid) {
        return invalid_result(format, rules);
    }
    if (is_nan(x) || is_nan(y)) {
        return nan_result_2(x, y, format, rules);
    }
    bool negative = x.negative != y.negative;
    if ((x.kind == Kind::infinity && y.kind == Kind::infinity) || (x.kind == Kind::zero && y.kind == Kind::zero)) {
        return invalid_result(format, rules);
    }
    if (x.kind == Kind::infinity) {
        return make_result(infinity_of(format, negative), 0);
    }
    if (y.kind == Kind::infinity) {
        return make_result(zero_of(format, negative), 0);
    }
    if (y.kind == Kind::zero) {
        return make_result(infinity_of(format, negative), float_divide_by_zero);
    }
    if (x.kind == Kind::zero) {
        return make_result(zero_of(format, negative), 0);
    }
    u32 p = f.precision;
    u128 ma = x.significand >> (128 - p);
    u128 mb = y.significand >> (128 - p);
    i32 exponent = x.exponent - y.exponent;
    if (ma < mb) {
        ma = ma << 1;
        exponent -= 1;
    }
    u128 quotient = 0;
    bool sticky = false;
    if (2 * p + 1 <= 128) {
        U128Division division = divide_u128(ma << p, mb);
        quotient = division.quotient;
        sticky = division.remainder != 0;
    } else {
        u128 remainder = ma;
        for (u32 step = 0; step <= p; step += 1) {
            quotient = quotient << 1;
            if (remainder >= mb) {
                remainder -= mb;
                quotient = quotient | 1;
            }
            remainder = remainder << 1;
        }
        sticky = remainder != 0;
    }
    u128 significand = quotient << (127 - p);
    if (sticky) {
        significand = significand | 1;
    }
    return round_pack(format, negative, exponent, significand, rounding, rules);
}

// The exact product as 256 bits (top bit at 255) and the addend placed at
// the same scale, added exactly with one bit of headroom and a sticky bit
// for the smaller operand, as in addition; then one rounding of the leading
// 128 bits with the rest folded into the sticky bit.
FloatResult float_fma(Float a, Float b, Float c, Rounding rounding, const FloatRules& rules) {
    require_same_format(a, b);
    require_same_format(a, c);
    FloatFormat format = a.format;
    Unpacked x = decode(a, rules.x87_noncanonical);
    Unpacked y = decode(b, rules.x87_noncanonical);
    Unpacked z = decode(c, rules.x87_noncanonical);
    if (x.kind == Kind::invalid || y.kind == Kind::invalid || z.kind == Kind::invalid) {
        return invalid_result(format, rules);
    }
    bool x_infinite = x.kind == Kind::infinity;
    bool y_infinite = y.kind == Kind::infinity;
    bool x_zero = x.kind == Kind::zero;
    bool y_zero = y.kind == Kind::zero;
    bool product_invalid = (x_infinite && y_zero) || (x_zero && y_infinite);
    if (is_nan(x) || is_nan(y) || is_nan(z)) {
        // Only z can be a NaN when the product is invalid.
        u8 flags = 0;
        if (product_invalid && !is_signaling(z)) {
            switch (rules.fma_inf_zero_nan) {
            case FmaInfZeroNan::raise_invalid:
                flags = float_invalid;
                break;
            case FmaInfZeroNan::raise_invalid_default_nan:
                return invalid_result(format, rules);
            case FmaInfZeroNan::quiet:
                break;
            default:
                trap(Fault::invariant, MIR_SITE);
            }
        }
        Unpacked ordered[3] = {x, y, z};
        switch (rules.fma_nan_order) {
        case FmaNanOrder::abc:
            break;
        case FmaNanOrder::bac:
            ordered[0] = y;
            ordered[1] = x;
            break;
        case FmaNanOrder::cab:
            ordered[0] = z;
            ordered[1] = x;
            ordered[2] = y;
            break;
        default:
            trap(Fault::invariant, MIR_SITE);
        }
        Span<const Unpacked> span = {ordered, 3};
        return nan_result(span, format, rules, flags);
    }
    if (product_invalid) {
        return invalid_result(format, rules);
    }
    bool negative = x.negative != y.negative;
    if (x_infinite || y_infinite) {
        if (z.kind == Kind::infinity && z.negative != negative) {
            return invalid_result(format, rules);
        }
        return make_result(infinity_of(format, negative), 0);
    }
    if (z.kind == Kind::infinity) {
        return make_result(infinity_of(format, z.negative), 0);
    }
    if (x_zero || y_zero) {
        if (z.kind == Kind::zero) {
            if (z.negative == negative) {
                return make_result(zero_of(format, negative), 0);
            }
            return make_result(zero_of(format, rounding == Rounding::downward), 0);
        }
        return repack(format, z, rules);
    }
    U256 product = multiply_128(x.significand, y.significand);
    i32 product_exponent = x.exponent + y.exponent + 1;
    if ((product.high & top_bit) == 0) {
        product = shift_left_256(product, 1);
        product_exponent -= 1;
    }
    if (z.kind == Kind::zero) {
        u128 significand = product.high;
        if (product.low != 0) {
            significand = significand | 1;
        }
        return round_pack(format, negative, product_exponent, significand, rounding, rules);
    }
    U256 addend = {z.significand, 0};
    i32 addend_exponent = z.exponent;
    // Both values are V * 2^(E - 255) with V's top bit at 255.
    i32 order = 0;
    if (product_exponent != addend_exponent) {
        order = product_exponent > addend_exponent ? 1 : -1;
    } else {
        order = compare_256(product, addend);
    }
    bool product_larger = order >= 0;
    U256 big = product_larger ? product : addend;
    U256 small = product_larger ? addend : product;
    i32 big_exponent = product_larger ? product_exponent : addend_exponent;
    i32 small_exponent = product_larger ? addend_exponent : product_exponent;
    bool big_negative = product_larger ? negative : z.negative;
    bool small_negative = product_larger ? z.negative : negative;
    u32 difference = static_cast<u32>(big_exponent - small_exponent);
    U256 big_aligned = shift_right_jam_256(big, 1);
    U256 small_aligned = shift_right_jam_256(shift_right_jam_256(small, 1), difference);
    U256 sum = {};
    if (big_negative == small_negative) {
        sum = add_256(big_aligned, small_aligned);
    } else {
        sum = sub_256(big_aligned, small_aligned);
        if (is_zero_256(sum)) {
            return make_result(zero_of(format, rounding == Rounding::downward), 0);
        }
    }
    u32 shift = leading_zeros_256(sum);
    U256 normalized = shift_left_256(sum, shift);
    u128 significand = normalized.high;
    if (normalized.low != 0) {
        significand = significand | 1;
    }
    i32 exponent = big_exponent + 1 - static_cast<i32>(shift);
    return round_pack(format, big_negative, exponent, significand, rounding, rules);
}

// value = m * 2^(e - (p - 1)) with m the p-bit significand. The radicand
// m * 2^k, k in {p + 1, p + 2} chosen so that e - (p - 1) - k is even, has
// 2p + 1 or 2p + 2 bits, so its integer root has exactly p + 1 bits; the
// remainder gives the sticky bit.
FloatResult float_sqrt(Float a, Rounding rounding, const FloatRules& rules) {
    FloatFormat format = a.format;
    const FormatParameters& f = format_parameters(format);
    Unpacked x = decode(a, rules.x87_noncanonical);
    if (x.kind == Kind::invalid) {
        return invalid_result(format, rules);
    }
    if (is_nan(x)) {
        return nan_result_1(x, format, rules);
    }
    if (x.kind == Kind::zero) {
        return make_result(zero_of(format, x.negative), 0);
    }
    if (x.negative) {
        return invalid_result(format, rules);
    }
    if (x.kind == Kind::infinity) {
        return make_result(infinity_of(format, false), 0);
    }
    u32 p = f.precision;
    u128 m = x.significand >> (128 - p);
    u32 k = (x.exponent & 1) == 0 ? p + 1 : p + 2;
    U256 radicand = {m >> (128 - k), m << k};
    SquareRoot root = square_root_256(radicand, p + 1);
    i32 half = (x.exponent - static_cast<i32>(p - 1) - static_cast<i32>(k)) / 2;
    i32 exponent = static_cast<i32>(p) + half;
    u128 significand = root.root << (127 - p);
    if (!root.exact) {
        significand = significand | 1;
    }
    return round_pack(format, false, exponent, significand, rounding, rules);
}

// With ma, mb the p-bit significands and d = ea - eb: for d < -1, |a| <
// |b| / 2 and the result is a. For d >= 0, in units of b's last place,
// a = ma * 2^d and b = mb; ma * 2^d mod mb is reduced in steps of up to 64
// bits (fewer where mb is wide: r * 2^step must stay below 2^128), and the
// quotient's parity is the low bit of the last step's quotient. For d = -1,
// in units of half of b's last place, a = ma and b = 2 mb with quotient 0.
// Then n rounds the quotient to nearest, ties to even, and the result is r
// or r - b, exact.
FloatResult float_remainder(Float a, Float b, const FloatRules& rules) {
    require_same_format(a, b);
    FloatFormat format = a.format;
    const FormatParameters& f = format_parameters(format);
    Unpacked x = decode(a, rules.x87_noncanonical);
    Unpacked y = decode(b, rules.x87_noncanonical);
    if (x.kind == Kind::invalid || y.kind == Kind::invalid) {
        return invalid_result(format, rules);
    }
    if (is_nan(x) || is_nan(y)) {
        return nan_result_2(x, y, format, rules);
    }
    if (x.kind == Kind::infinity || y.kind == Kind::zero) {
        return invalid_result(format, rules);
    }
    if (y.kind == Kind::infinity || x.kind == Kind::zero) {
        return repack(format, x, rules);
    }
    u32 p = f.precision;
    u128 ma = x.significand >> (128 - p);
    u128 mb = y.significand >> (128 - p);
    i32 d = x.exponent - y.exponent;
    if (d < -1) {
        return repack(format, x, rules);
    }
    u128 divisor = mb;
    u128 r = ma;
    bool odd = false;
    i32 unit = y.exponent - static_cast<i32>(p - 1);
    if (d == -1) {
        divisor = mb << 1;
        unit -= 1;
    } else {
        if (r >= mb) {
            r -= mb;
            odd = true;
        } else {
            odd = false;
        }
        u32 step_limit = 128 - p;
        if (step_limit > 64) {
            step_limit = 64;
        }
        u32 remaining = static_cast<u32>(d);
        while (remaining > 0) {
            u32 step = remaining < step_limit ? remaining : step_limit;
            U128Division division = divide_u128(r << step, mb);
            r = division.remainder;
            odd = (division.quotient & 1) != 0;
            remaining -= step;
        }
    }
    u128 twice = r << 1;
    bool past_half = twice > divisor || (twice == divisor && odd);
    bool negative = x.negative;
    u128 result = r;
    if (past_half) {
        result = divisor - r;
        negative = !negative;
    }
    if (result == 0) {
        return make_result(zero_of(format, x.negative), 0);
    }
    return pack_integer(format, negative, result, unit, Rounding::toward_zero, rules);
}

// ---- Conversion and rounding to integral ----------------------------------------

FloatResult float_convert(Float a, FloatFormat to, Rounding rounding, const FloatRules& rules) {
    Unpacked x = decode(a, rules.x87_noncanonical);
    require_format(to);
    if (x.kind == Kind::invalid) {
        return invalid_result(to, rules);
    }
    if (is_nan(x)) {
        return nan_result_1(x, to, rules);
    }
    if (x.kind == Kind::zero) {
        return make_result(zero_of(to, x.negative), 0);
    }
    if (x.kind == Kind::infinity) {
        return make_result(infinity_of(to, x.negative), 0);
    }
    return round_pack(to, x.negative, x.exponent, x.significand, rounding, rules);
}

// A finite value with exponent at or above p - 1 is an integer already.
// Otherwise the significand is shifted right to its integer part (127 - e
// bits, any count) and rounded by the mode.
FloatResult float_round_to_integral(Float a, Rounding rounding, const FloatRules& rules, bool raise_inexact) {
    FloatFormat format = a.format;
    const FormatParameters& f = format_parameters(format);
    Unpacked x = decode(a, rules.x87_noncanonical);
    if (x.kind == Kind::invalid) {
        return invalid_result(format, rules);
    }
    if (is_nan(x)) {
        return nan_result_1(x, format, rules);
    }
    if (x.kind != Kind::finite || x.exponent >= static_cast<i32>(f.precision) - 1) {
        return repack(format, x, rules);
    }
    i64 drop_wide = 127 - static_cast<i64>(x.exponent);
    u32 drop = drop_wide > 200 ? 200 : static_cast<u32>(drop_wide);
    RoundedInteger rounded = round_shift(x.significand, drop, x.negative, rounding);
    u8 flags = 0;
    if (rounded.inexact && raise_inexact) {
        flags = float_inexact;
    }
    if (rounded.value == 0) {
        return make_result(zero_of(format, x.negative), flags);
    }
    FloatResult result = pack_integer(format, x.negative, rounded.value, 0, Rounding::toward_zero, rules);
    result.flags = make_flags(flags);
    return result;
}

// ---- Comparison -------------------------------------------------------------------------

namespace {

FloatComparison make_comparison(FloatOrder order, u8 flags) {
    FloatComparison comparison = {order, make_flags(flags)};
    return comparison;
}

// Order of magnitudes: zero, then finite by exponent and significand, then
// infinity.
i32 compare_magnitude(const Unpacked& x, const Unpacked& y) {
    u32 rank_x = x.kind == Kind::zero ? 0 : (x.kind == Kind::finite ? 1 : 2);
    u32 rank_y = y.kind == Kind::zero ? 0 : (y.kind == Kind::finite ? 1 : 2);
    if (rank_x != rank_y) {
        return rank_x < rank_y ? -1 : 1;
    }
    if (rank_x != 1) {
        return 0;
    }
    if (x.exponent != y.exponent) {
        return x.exponent < y.exponent ? -1 : 1;
    }
    if (x.significand != y.significand) {
        return x.significand < y.significand ? -1 : 1;
    }
    return 0;
}

FloatComparison compare_floats(Float a, Float b, bool signaling) {
    require_same_format(a, b);
    Unpacked x = decode(a, X87Noncanonical::pseudo_denormal_value);
    Unpacked y = decode(b, X87Noncanonical::pseudo_denormal_value);
    if (x.kind == Kind::invalid || y.kind == Kind::invalid) {
        return make_comparison(FloatOrder::unordered, float_invalid);
    }
    if (is_nan(x) || is_nan(y)) {
        bool raise = signaling || is_signaling(x) || is_signaling(y);
        return make_comparison(FloatOrder::unordered, raise ? float_invalid : 0);
    }
    if (x.kind == Kind::zero && y.kind == Kind::zero) {
        return make_comparison(FloatOrder::equal, 0);
    }
    if (x.negative != y.negative) {
        return make_comparison(x.negative ? FloatOrder::less : FloatOrder::greater, 0);
    }
    i32 magnitude = compare_magnitude(x, y);
    if (x.negative) {
        magnitude = -magnitude;
    }
    if (magnitude < 0) {
        return make_comparison(FloatOrder::less, 0);
    }
    if (magnitude > 0) {
        return make_comparison(FloatOrder::greater, 0);
    }
    return make_comparison(FloatOrder::equal, 0);
}

} // namespace

FloatComparison float_compare_quiet(Float a, Float b) {
    return compare_floats(a, b, false);
}

FloatComparison float_compare_signaling(Float a, Float b) {
    return compare_floats(a, b, true);
}

// ---- Integer conversions ----------------------------------------------------------------

namespace {

// The rules' integer for a NaN (nan) or an out-of-range value of sign
// `negative`.
FixedInt overflow_integer(u32 width, Interpret interpret, bool negative, bool nan, const FloatRules& rules) {
    switch (rules.int_conversion_overflow) {
    case IntegerOverflow::indefinite:
        if (interpret == Interpret::as_signed) {
            return fixed_minimum(width, interpret);
        }
        return fixed_maximum(width, interpret);
    case IntegerOverflow::saturate:
        if (nan) {
            return fixed_zero(width);
        }
        if (negative) {
            return fixed_minimum(width, interpret);
        }
        return fixed_maximum(width, interpret);
    }
    trap(Fault::invariant, MIR_SITE);
}

FloatToFixed make_to_fixed(FixedInt value, u8 flags) {
    FloatToFixed result = {value, make_flags(flags)};
    return result;
}

} // namespace

FloatToFixed float_to_fixed(Float a, u32 width, Interpret interpret, Rounding rounding, const FloatRules& rules) {
    require(width >= 1 && width <= 128, MIR_SITE);
    Unpacked x = decode(a, rules.x87_noncanonical);
    if (x.kind == Kind::invalid || x.kind == Kind::nan) {
        return make_to_fixed(overflow_integer(width, interpret, x.negative, true, rules), float_invalid);
    }
    if (x.kind == Kind::infinity) {
        return make_to_fixed(overflow_integer(width, interpret, x.negative, false, rules), float_invalid);
    }
    if (x.kind == Kind::zero) {
        return make_to_fixed(fixed_zero(width), 0);
    }
    if (x.exponent >= 128) {
        return make_to_fixed(overflow_integer(width, interpret, x.negative, false, rules), float_invalid);
    }
    i64 drop_wide = 127 - static_cast<i64>(x.exponent);
    u32 drop = drop_wide > 200 ? 200 : static_cast<u32>(drop_wide);
    RoundedInteger rounded = round_shift(x.significand, drop, x.negative, rounding);
    u128 magnitude = rounded.value;
    u128 width_mask = width == 128 ? all_ones : (u128{1} << width) - 1;
    bool in_range = false;
    if (interpret == Interpret::as_unsigned) {
        in_range = x.negative ? magnitude == 0 : magnitude <= width_mask;
    } else {
        u128 half = u128{1} << (width - 1);
        in_range = x.negative ? magnitude <= half : magnitude < half;
    }
    if (!in_range) {
        return make_to_fixed(overflow_integer(width, interpret, x.negative, false, rules), float_invalid);
    }
    u128 bits = magnitude;
    if (x.negative) {
        bits = u128{0} - magnitude;
    }
    FixedInt value = {bits & width_mask, width};
    return make_to_fixed(value, rounded.inexact ? float_inexact : 0);
}

FloatResult fixed_to_float(FixedInt a, Interpret interpret, FloatFormat to, Rounding rounding, const FloatRules& rules) {
    // fixed_truncate checks the record's canonical form and returns it unchanged.
    FixedInt value = fixed_truncate(a, a.width);
    require_format(to);
    bool negative = interpret == Interpret::as_signed && ((value.bits >> (value.width - 1)) & 1) != 0;
    u128 magnitude = value.bits;
    if (negative) {
        u128 mask = value.width == 128 ? all_ones : (u128{1} << value.width) - 1;
        magnitude = (u128{0} - value.bits) & mask;
    }
    if (magnitude == 0) {
        return make_result(zero_of(to, false), 0);
    }
    return pack_integer(to, negative, magnitude, 0, rounding, rules);
}

// ---- Classification ------------------------------------------------------------------------

FloatClass float_class(Float a) {
    require_float(a);
    const FormatParameters& f = format_parameters(a.format);
    u32 p = f.precision;
    bool negative = ((a.bits >> (f.width - 1)) & 1) != 0;
    u32 biased = static_cast<u32>(a.bits >> f.exponent_shift) & f.exponent_all_ones;
    u128 stored = a.bits & f.stored_mask;
    u128 fraction = stored & ((u128{1} << (p - 1)) - 1);
    bool explicit_integer = f.explicit_bit != 0;
    bool integer_bit = (stored & f.explicit_bit) != 0;
    if (biased == f.exponent_all_ones) {
        if (explicit_integer && !integer_bit) {
            return FloatClass::invalid_encoding;
        }
        if (fraction == 0) {
            return negative ? FloatClass::negative_infinity : FloatClass::positive_infinity;
        }
        if (((fraction >> (p - 2)) & 1) != 0) {
            return FloatClass::quiet_nan;
        }
        return FloatClass::signaling_nan;
    }
    if (biased == 0) {
        if (explicit_integer && integer_bit) {
            return FloatClass::invalid_encoding; // pseudo-denormal
        }
        if (fraction == 0) {
            return negative ? FloatClass::negative_zero : FloatClass::positive_zero;
        }
        return negative ? FloatClass::negative_subnormal : FloatClass::positive_subnormal;
    }
    if (explicit_integer && !integer_bit) {
        return FloatClass::invalid_encoding; // unnormal
    }
    return negative ? FloatClass::negative_normal : FloatClass::positive_normal;
}

Float float_default_nan(FloatFormat format, const FloatRules& rules) {
    return default_nan_of(format, rules);
}

// ---- Minimum and maximum --------------------------------------------------------------

namespace {

// -1, 0, 1 for two numbers (neither a NaN) with -0 below +0: of different
// signs the negative one is less, zeros included.
i32 order_with_signed_zeros(const Unpacked& x, const Unpacked& y) {
    if (x.negative != y.negative) {
        return x.negative ? -1 : 1;
    }
    i32 magnitude = compare_magnitude(x, y);
    if (x.negative) {
        magnitude = -magnitude;
    }
    return magnitude;
}

// minNum (want_less) or maxNum, IEEE 754-2008.
FloatResult select_num(Float a, Float b, const FloatRules& rules, bool want_less) {
    require_same_format(a, b);
    FloatFormat format = a.format;
    Unpacked x = decode(a, rules.x87_noncanonical);
    Unpacked y = decode(b, rules.x87_noncanonical);
    if (x.kind == Kind::invalid || y.kind == Kind::invalid) {
        return invalid_result(format, rules);
    }
    bool any_signaling = is_signaling(x) || is_signaling(y);
    if (any_signaling || (is_nan(x) && is_nan(y))) {
        return nan_result_2(x, y, format, rules);
    }
    if (is_nan(x)) {
        return repack(format, y, rules);
    }
    if (is_nan(y)) {
        return repack(format, x, rules);
    }
    i32 order = order_with_signed_zeros(x, y);
    bool take_x = want_less ? order <= 0 : order >= 0;
    return repack(format, take_x ? x : y, rules);
}

// minimum (want_less) or maximum, IEEE 754-2019.
FloatResult select_propagating(Float a, Float b, const FloatRules& rules, bool want_less) {
    require_same_format(a, b);
    FloatFormat format = a.format;
    Unpacked x = decode(a, rules.x87_noncanonical);
    Unpacked y = decode(b, rules.x87_noncanonical);
    if (x.kind == Kind::invalid || y.kind == Kind::invalid) {
        return invalid_result(format, rules);
    }
    if (is_nan(x) || is_nan(y)) {
        return nan_result_2(x, y, format, rules);
    }
    i32 order = order_with_signed_zeros(x, y);
    bool take_x = want_less ? order <= 0 : order >= 0;
    return repack(format, take_x ? x : y, rules);
}

// MINSD (want_less) or MAXSD: a only when strictly less (greater).
FloatResult select_x86(Float a, Float b, bool want_less) {
    require_same_format(a, b);
    Unpacked x = decode(a, X87Noncanonical::pseudo_denormal_value);
    Unpacked y = decode(b, X87Noncanonical::pseudo_denormal_value);
    bool unordered = is_nan(x) || is_nan(y) || x.kind == Kind::invalid || y.kind == Kind::invalid;
    if (unordered) {
        return make_result(b, float_invalid);
    }
    if (x.kind == Kind::zero && y.kind == Kind::zero) {
        return make_result(b, 0);
    }
    i32 order = order_with_signed_zeros(x, y);
    bool take_a = want_less ? order < 0 : order > 0;
    return make_result(take_a ? a : b, 0);
}

} // namespace

FloatResult float_min_num(Float a, Float b, const FloatRules& rules) {
    return select_num(a, b, rules, true);
}

FloatResult float_max_num(Float a, Float b, const FloatRules& rules) {
    return select_num(a, b, rules, false);
}

FloatResult float_minimum(Float a, Float b, const FloatRules& rules) {
    return select_propagating(a, b, rules, true);
}

FloatResult float_maximum(Float a, Float b, const FloatRules& rules) {
    return select_propagating(a, b, rules, false);
}

FloatResult float_min_x86(Float a, Float b) {
    return select_x86(a, b, true);
}

FloatResult float_max_x86(Float a, Float b) {
    return select_x86(a, b, false);
}

// ---- Exponents ----------------------------------------------------------------------------

// The exponent moves by n in 64 bits and is clamped well past both ends of
// every format's range, where round_pack's result no longer depends on it.
FloatResult float_scale_b(Float a, i32 n, Rounding rounding, const FloatRules& rules) {
    FloatFormat format = a.format;
    Unpacked x = decode(a, rules.x87_noncanonical);
    if (x.kind == Kind::invalid) {
        return invalid_result(format, rules);
    }
    if (is_nan(x)) {
        return nan_result_1(x, format, rules);
    }
    if (x.kind != Kind::finite) {
        return repack(format, x, rules);
    }
    i64 exponent = static_cast<i64>(x.exponent) + n;
    constexpr i64 clamp = i64{1} << 20;
    if (exponent > clamp) {
        exponent = clamp;
    }
    if (exponent < -clamp) {
        exponent = -clamp;
    }
    return round_pack(format, x.negative, static_cast<i32>(exponent), x.significand, rounding, rules);
}

FloatResult float_log_b(Float a, const FloatRules& rules) {
    FloatFormat format = a.format;
    Unpacked x = decode(a, rules.x87_noncanonical);
    if (x.kind == Kind::invalid) {
        return invalid_result(format, rules);
    }
    if (is_nan(x)) {
        return nan_result_1(x, format, rules);
    }
    if (x.kind == Kind::zero) {
        return make_result(infinity_of(format, true), float_divide_by_zero);
    }
    if (x.kind == Kind::infinity) {
        return make_result(infinity_of(format, false), 0);
    }
    FixedInt exponent = fixed_from_i64(x.exponent, 32);
    return fixed_to_float(exponent, Interpret::as_signed, format, Rounding::nearest_even, rules);
}

Result<i32> float_ilogb(Float a) {
    Unpacked x = decode(a, X87Noncanonical::pseudo_denormal_value);
    if (x.kind == Kind::zero) {
        return failure(Status::invalid, float_ilogb_zero);
    }
    if (x.kind == Kind::infinity) {
        return failure(Status::invalid, float_ilogb_infinity);
    }
    if (x.kind != Kind::finite) {
        return failure(Status::invalid, float_ilogb_nan);
    }
    return success(x.exponent);
}

// ---- Neighbours ---------------------------------------------------------------------------

namespace {

// nextUp (up) or nextDown. A finite value is N * 2^q with q the exponent of
// its last place; the neighbour away from zero is N + 1, the one toward
// zero N - 1, except that below a power of two in a normal binade the step
// halves (2N - 1 at q - 1). Every neighbour is representable, so packing is
// exact; only the step from the largest finite value leaves the format.
FloatResult next_step(Float a, const FloatRules& rules, bool up) {
    FloatFormat format = a.format;
    const FormatParameters& f = format_parameters(format);
    Unpacked x = decode(a, rules.x87_noncanonical);
    if (x.kind == Kind::invalid) {
        return invalid_result(format, rules);
    }
    if (is_nan(x)) {
        return nan_result_1(x, format, rules);
    }
    if (x.kind == Kind::zero) {
        return make_result(make_float(format, sign_bit(f, !up) | 1), 0);
    }
    if (x.kind == Kind::infinity) {
        if (x.negative == up) { // toward zero: nextUp(-inf), nextDown(+inf)
            return make_result(largest_of(format, x.negative), 0);
        }
        return make_result(infinity_of(format, x.negative), 0);
    }
    u32 p = f.precision;
    i32 emin = minimum_exponent(f);
    i32 emax = f.bias;
    u128 normalized = x.significand >> (128 - p);
    i32 e = x.exponent;
    u128 n = normalized;
    i32 q = e - static_cast<i32>(p - 1);
    if (e < emin) {
        n = normalized >> static_cast<u32>(emin - e);
        q = emin - static_cast<i32>(p - 1);
    }
    bool away = up != x.negative;
    u128 stepped = 0;
    i32 exponent = q;
    if (away) {
        stepped = n + 1;
        if ((stepped >> p) != 0 && e == emax) {
            return make_result(infinity_of(format, x.negative), 0);
        }
    } else {
        bool power_of_two = n == (u128{1} << (p - 1));
        if (power_of_two && e > emin) {
            stepped = 2 * n - 1;
            exponent = q - 1;
        } else {
            stepped = n - 1;
        }
        if (stepped == 0) {
            return make_result(zero_of(format, x.negative), 0);
        }
    }
    FloatResult result = pack_integer(format, x.negative, stepped, exponent, Rounding::toward_zero, rules);
    result.flags = make_flags(0);
    return result;
}

} // namespace

FloatResult float_next_up(Float a, const FloatRules& rules) {
    return next_step(a, rules, true);
}

FloatResult float_next_down(Float a, const FloatRules& rules) {
    return next_step(a, rules, false);
}

// ---- Signs and total order ------------------------------------------------------------------

Float float_copy_sign(Float a, Float b) {
    require_same_format(a, b);
    require_float(a);
    require_float(b);
    const FormatParameters& f = format_parameters(a.format);
    u128 sign = sign_bit(f, true);
    return make_float(a.format, (a.bits & ~sign) | (b.bits & sign));
}

Float float_abs(Float a) {
    require_float(a);
    const FormatParameters& f = format_parameters(a.format);
    return make_float(a.format, a.bits & ~sign_bit(f, true));
}

Float float_negate(Float a) {
    require_float(a);
    const FormatParameters& f = format_parameters(a.format);
    return make_float(a.format, a.bits ^ sign_bit(f, true));
}

// With the quiet bit the most significant fraction bit, sign-magnitude order
// of the encodings is the total order: a signaling NaN's magnitude lies
// below a quiet NaN's of the same payload, payloads order the rest.
i32 float_total_order(Float a, Float b) {
    require_same_format(a, b);
    require_float(a);
    require_float(b);
    const FormatParameters& f = format_parameters(a.format);
    u128 sign = sign_bit(f, true);
    bool a_negative = (a.bits & sign) != 0;
    bool b_negative = (b.bits & sign) != 0;
    if (a_negative != b_negative) {
        return a_negative ? -1 : 1;
    }
    u128 a_magnitude = a.bits & ~sign;
    u128 b_magnitude = b.bits & ~sign;
    i32 order = 0;
    if (a_magnitude < b_magnitude) {
        order = -1;
    } else if (a_magnitude > b_magnitude) {
        order = 1;
    }
    if (a_negative) {
        order = -order;
    }
    return order;
}

} // namespace mir::core
