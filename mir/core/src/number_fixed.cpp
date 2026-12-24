// MIR.Core module 8, `number`: fixed-width integers and divide_u128. See
// number.hpp for every contract.

#include "mir/core/number.hpp"

namespace mir::core {

namespace {

constexpr u128 all_ones = ~u128{0};

// The low `width` bits set; width in 1..128.
u128 width_mask(u32 width) {
    if (width >= 128) {
        return all_ones;
    }
    u128 mask = (u128{1} << width) - 1;
    return mask;
}

void require_width(u32 width) {
    require(width >= 1 && width <= 128, MIR_SITE);
}

// Width in range and nothing above it: the representation invariant.
void require_canonical(FixedInt a) {
    require_width(a.width);
    require((a.bits & ~width_mask(a.width)) == 0, MIR_SITE);
}

void require_pair(FixedInt a, FixedInt b) {
    require_canonical(a);
    require_canonical(b);
    require(a.width == b.width, MIR_SITE);
}

FixedInt make(u128 bits, u32 width) {
    FixedInt value = {bits & width_mask(width), width};
    return value;
}

bool is_negative(FixedInt a) {
    bool negative = ((a.bits >> (a.width - 1)) & 1) != 0;
    return negative;
}

// The value sign-extended to all 128 bits.
u128 sign_extended(FixedInt a) {
    if (is_negative(a)) {
        return a.bits | ~width_mask(a.width);
    }
    return a.bits;
}

// |a| under as_signed, which fits in `width` bits as an unsigned number
// (the minimum's magnitude is 2^(width-1)).
u128 magnitude(FixedInt a) {
    if (is_negative(a)) {
        u128 positive = (u128{0} - a.bits) & width_mask(a.width);
        return positive;
    }
    return a.bits;
}

u32 leading_zeros_128(u128 value) {
    u64 high = static_cast<u64>(value >> 64);
    if (high != 0) {
        return leading_zeros(high);
    }
    u32 count = 64 + leading_zeros(static_cast<u64>(value));
    return count;
}

u32 trailing_zeros_128(u128 value) {
    u64 low = static_cast<u64>(value);
    if (low != 0) {
        return trailing_zeros(low);
    }
    u32 count = 64 + trailing_zeros(static_cast<u64>(value >> 64));
    return count;
}

// The 256-bit product of two 128-bit values from four 64-by-64-to-128-bit
// products, schoolbook with explicit carries.
struct Product256 {
    u128 high;
    u128 low;
};

Product256 multiply_128(u128 a, u128 b) {
    u128 a0 = static_cast<u64>(a);
    u128 a1 = static_cast<u64>(a >> 64);
    u128 b0 = static_cast<u64>(b);
    u128 b1 = static_cast<u64>(b >> 64);
    u128 p00 = a0 * b0;
    u128 p01 = a0 * b1;
    u128 p10 = a1 * b0;
    u128 p11 = a1 * b1;
    // Column 64: high half of p00 plus the low halves of the cross terms.
    u128 middle = (p00 >> 64) + static_cast<u64>(p01) + static_cast<u64>(p10);
    Product256 product = {};
    product.low = (middle << 64) | static_cast<u64>(p00);
    product.high = p11 + (p01 >> 64) + (p10 >> 64) + (middle >> 64);
    return product;
}

// The 128-by-64-bit step of algorithm D: (high:low) / divisor with
// high < divisor, so the quotient fits in 64 bits. Digits are 32-bit halves
// of the normalized divisor; each quotient digit is estimated from the top
// two remainder digits and corrected at most twice (Hacker's Delight, 2nd
// ed., figure 9-3, `divlu`).
u64 divide_128_by_64(u64 high, u64 low, u64 divisor, u64& remainder) {
    require(high < divisor, MIR_SITE);
    constexpr u64 base = u64{1} << 32;
    u32 shift = leading_zeros(divisor);
    u64 v = divisor << shift;
    u64 vn1 = v >> 32;
    u64 vn0 = v & 0xFFFFFFFF;
    u64 un32 = high << shift;
    if (shift != 0) {
        un32 = un32 | (low >> (64 - shift));
    }
    u64 un10 = low << shift;
    u64 un1 = un10 >> 32;
    u64 un0 = un10 & 0xFFFFFFFF;

    u64 q1 = un32 / vn1;
    u64 rhat = un32 - q1 * vn1;
    while (q1 >= base || q1 * vn0 > base * rhat + un1) {
        q1 -= 1;
        rhat += vn1;
        if (rhat >= base) {
            break;
        }
    }
    u64 un21 = un32 * base + un1 - q1 * v;

    u64 q0 = un21 / vn1;
    rhat = un21 - q0 * vn1;
    while (q0 >= base || q0 * vn0 > base * rhat + un0) {
        q0 -= 1;
        rhat += vn1;
        if (rhat >= base) {
            break;
        }
    }
    remainder = (un21 * base + un0 - q0 * v) >> shift;
    u64 quotient = q1 * base + q0;
    return quotient;
}

FixedOverflow overflow_result(FixedInt value, bool overflow) {
    FixedOverflow result = {value, overflow};
    return result;
}

} // namespace

// ---- Construction and reading -----------------------------------------------

FixedInt fixed_from_u64(u64 value, u32 width) {
    require_width(width);
    FixedInt result = make(value, width);
    return result;
}

FixedInt fixed_from_i64(i64 value, u32 width) {
    require_width(width);
    u128 bits = static_cast<u64>(value);
    if (value < 0) {
        bits = bits | (all_ones << 64);
    }
    FixedInt result = make(bits, width);
    return result;
}

FixedInt fixed_from_u128(u128 value, u32 width) {
    require_width(width);
    FixedInt result = make(value, width);
    return result;
}

i64 fixed_to_i64(FixedInt value) {
    require_canonical(value);
    require(value.width <= 64, MIR_SITE);
    u64 bits = static_cast<u64>(sign_extended(value));
    i64 result = static_cast<i64>(bits);
    return result;
}

u64 fixed_to_u64(FixedInt value) {
    require_canonical(value);
    require(value.width <= 64, MIR_SITE);
    u64 result = static_cast<u64>(value.bits);
    return result;
}

FixedInt fixed_zero(u32 width) {
    require_width(width);
    FixedInt result = {0, width};
    return result;
}

FixedInt fixed_minimum(u32 width, Interpret interpret) {
    require_width(width);
    if (interpret == Interpret::as_unsigned) {
        return fixed_zero(width);
    }
    FixedInt result = {u128{1} << (width - 1), width};
    return result;
}

FixedInt fixed_maximum(u32 width, Interpret interpret) {
    require_width(width);
    u128 mask = width_mask(width);
    if (interpret == Interpret::as_unsigned) {
        FixedInt result = {mask, width};
        return result;
    }
    FixedInt result = {mask >> 1, width};
    return result;
}

// ---- Wrapping operations ------------------------------------------------------

FixedInt fixed_add(FixedInt a, FixedInt b) {
    require_pair(a, b);
    FixedInt result = make(a.bits + b.bits, a.width);
    return result;
}

FixedInt fixed_sub(FixedInt a, FixedInt b) {
    require_pair(a, b);
    FixedInt result = make(a.bits - b.bits, a.width);
    return result;
}

FixedInt fixed_mul(FixedInt a, FixedInt b) {
    require_pair(a, b);
    FixedInt result = make(a.bits * b.bits, a.width);
    return result;
}

FixedInt fixed_negate(FixedInt a) {
    require_canonical(a);
    FixedInt result = make(u128{0} - a.bits, a.width);
    return result;
}

FixedInt fixed_and(FixedInt a, FixedInt b) {
    require_pair(a, b);
    FixedInt result = {a.bits & b.bits, a.width};
    return result;
}

FixedInt fixed_or(FixedInt a, FixedInt b) {
    require_pair(a, b);
    FixedInt result = {a.bits | b.bits, a.width};
    return result;
}

FixedInt fixed_xor(FixedInt a, FixedInt b) {
    require_pair(a, b);
    FixedInt result = {a.bits ^ b.bits, a.width};
    return result;
}

FixedInt fixed_not(FixedInt a) {
    require_canonical(a);
    FixedInt result = make(~a.bits, a.width);
    return result;
}

// ---- Overflow-reporting operations ----------------------------------------------

// Unsigned: a carry out of bit width-1, which for width 128 is a wrap of the
// u128 sum. Signed: operands of one sign giving a result of the other.
FixedOverflow fixed_add_overflow(FixedInt a, FixedInt b, Interpret interpret) {
    require_pair(a, b);
    u128 sum = a.bits + b.bits;
    FixedInt value = make(sum, a.width);
    bool overflow = false;
    if (interpret == Interpret::as_unsigned) {
        if (a.width == 128) {
            overflow = sum < a.bits;
        } else {
            overflow = (sum >> a.width) != 0;
        }
    } else {
        bool sign_a = is_negative(a);
        overflow = sign_a == is_negative(b) && is_negative(value) != sign_a;
    }
    return overflow_result(value, overflow);
}

// Unsigned: a borrow, a < b. Signed: operands of different signs giving a
// result whose sign differs from a's.
FixedOverflow fixed_sub_overflow(FixedInt a, FixedInt b, Interpret interpret) {
    require_pair(a, b);
    FixedInt value = make(a.bits - b.bits, a.width);
    bool overflow = false;
    if (interpret == Interpret::as_unsigned) {
        overflow = a.bits < b.bits;
    } else {
        bool sign_a = is_negative(a);
        overflow = sign_a != is_negative(b) && is_negative(value) != sign_a;
    }
    return overflow_result(value, overflow);
}

// The exact product of the magnitudes as 256 bits, checked against the
// bound of the interpretation: 2^width - 1 unsigned; 2^(width-1) - 1 for a
// nonnegative signed product and 2^(width-1) for a negative one.
FixedOverflow fixed_mul_overflow(FixedInt a, FixedInt b, Interpret interpret) {
    require_pair(a, b);
    FixedInt value = make(a.bits * b.bits, a.width);
    u32 width = a.width;
    bool overflow = false;
    if (interpret == Interpret::as_unsigned) {
        Product256 product = multiply_128(a.bits, b.bits);
        overflow = product.high != 0 || (product.low & ~width_mask(width)) != 0;
    } else {
        Product256 product = multiply_128(magnitude(a), magnitude(b));
        bool negative = is_negative(a) != is_negative(b);
        u128 bound = (u128{1} << (width - 1)) - 1;
        if (negative) {
            bound = u128{1} << (width - 1);
        }
        overflow = product.high != 0 || product.low > bound;
    }
    return overflow_result(value, overflow);
}

// ---- Division -------------------------------------------------------------------

Result<FixedInt> fixed_divide(FixedInt a, FixedInt b, Interpret interpret) {
    require_pair(a, b);
    u32 width = a.width;
    if (b.bits == 0) {
        return failure(Status::invalid, fixed_zero(width));
    }
    if (interpret == Interpret::as_unsigned) {
        U128Division division = divide_u128(a.bits, b.bits);
        return success(make(division.quotient, width));
    }
    U128Division division = divide_u128(magnitude(a), magnitude(b));
    u128 quotient = division.quotient;
    if (is_negative(a) != is_negative(b)) {
        quotient = u128{0} - quotient;
    }
    FixedInt value = make(quotient, width);
    bool minimum_by_minus_one = a.bits == (u128{1} << (width - 1)) && b.bits == width_mask(width);
    if (minimum_by_minus_one) {
        return failure(Status::limit, value);
    }
    return success(value);
}

Result<FixedInt> fixed_remainder(FixedInt a, FixedInt b, Interpret interpret) {
    require_pair(a, b);
    u32 width = a.width;
    if (b.bits == 0) {
        return failure(Status::invalid, fixed_zero(width));
    }
    if (interpret == Interpret::as_unsigned) {
        U128Division division = divide_u128(a.bits, b.bits);
        return success(make(division.remainder, width));
    }
    U128Division division = divide_u128(magnitude(a), magnitude(b));
    u128 remainder = division.remainder;
    if (is_negative(a)) {
        remainder = u128{0} - remainder;
    }
    FixedInt value = make(remainder, width);
    bool minimum_by_minus_one = a.bits == (u128{1} << (width - 1)) && b.bits == width_mask(width);
    if (minimum_by_minus_one) {
        return failure(Status::limit, value);
    }
    return success(value);
}

// ---- Shifts, comparison, width changes, counts ---------------------------------

Result<FixedInt> fixed_shift_left(FixedInt a, u32 count) {
    require_canonical(a);
    if (count >= a.width) {
        return failure(Status::invalid, fixed_zero(a.width));
    }
    return success(make(a.bits << count, a.width));
}

// Arithmetic: the sign-extended value shifted logically, with the vacated
// top `count` bits of the 128 refilled with the sign, then reduced to width.
Result<FixedInt> fixed_shift_right(FixedInt a, u32 count, Interpret interpret) {
    require_canonical(a);
    if (count >= a.width) {
        return failure(Status::invalid, fixed_zero(a.width));
    }
    if (interpret == Interpret::as_unsigned || !is_negative(a)) {
        return success(make(a.bits >> count, a.width));
    }
    u128 shifted = sign_extended(a) >> count;
    u128 fill = ~(all_ones >> count);
    return success(make(shifted | fill, a.width));
}

// Signed order is unsigned order after flipping the sign bit.
i32 fixed_compare(FixedInt a, FixedInt b, Interpret interpret) {
    require_pair(a, b);
    u128 x = a.bits;
    u128 y = b.bits;
    if (interpret == Interpret::as_signed) {
        u128 sign = u128{1} << (a.width - 1);
        x = x ^ sign;
        y = y ^ sign;
    }
    if (x < y) {
        return -1;
    }
    if (x > y) {
        return 1;
    }
    return 0;
}

FixedInt fixed_extend(FixedInt a, u32 width, Interpret interpret) {
    require_canonical(a);
    require(width >= a.width && width <= 128, MIR_SITE);
    if (interpret == Interpret::as_unsigned) {
        FixedInt result = {a.bits, width};
        return result;
    }
    FixedInt result = make(sign_extended(a), width);
    return result;
}

FixedInt fixed_truncate(FixedInt a, u32 width) {
    require_canonical(a);
    require(width >= 1 && width <= a.width, MIR_SITE);
    FixedInt result = make(a.bits, width);
    return result;
}

u32 fixed_leading_zeros(FixedInt a) {
    require_canonical(a);
    if (a.bits == 0) {
        return a.width;
    }
    u32 count = leading_zeros_128(a.bits) - (128 - a.width);
    return count;
}

u32 fixed_trailing_zeros(FixedInt a) {
    require_canonical(a);
    if (a.bits == 0) {
        return a.width;
    }
    u32 count = trailing_zeros_128(a.bits);
    return count;
}

u32 fixed_population(FixedInt a) {
    require_canonical(a);
    u32 count = population(static_cast<u64>(a.bits)) + population(static_cast<u64>(a.bits >> 64));
    return count;
}

// ---- divide_u128 ----------------------------------------------------------------

// Cases by the divisor's width. A divisor below 2^64: two 128-by-64 steps,
// the first on the dividend's high digit alone (high < divisor is then
// guaranteed for the second). A wider divisor: the quotient is below 2^64;
// estimate it from the top 64 bits of the normalized divisor and half the
// dividend (so the step's precondition holds), then correct it once
// (Hacker's Delight, 2nd ed., section 9-5, `divlu` for 128 by 128).
U128Division divide_u128(u128 dividend, u128 divisor) {
    require(divisor != 0, MIR_SITE);
    U128Division division = {0, dividend};
    if (dividend < divisor) {
        return division;
    }
    u64 divisor_high = static_cast<u64>(divisor >> 64);
    if (divisor_high == 0) {
        u64 d = static_cast<u64>(divisor);
        u64 n_high = static_cast<u64>(dividend >> 64);
        u64 n_low = static_cast<u64>(dividend);
        if (n_high == 0) {
            division.quotient = n_low / d;
            division.remainder = n_low % d;
            return division;
        }
        u64 q_high = n_high / d;
        u64 r_high = n_high % d;
        u64 r = 0;
        u64 q_low = divide_128_by_64(r_high, n_low, d, r);
        division.quotient = (static_cast<u128>(q_high) << 64) | q_low;
        division.remainder = r;
        return division;
    }
    u32 shift = leading_zeros(divisor_high);
    u64 v1 = static_cast<u64>((divisor << shift) >> 64);
    u128 u1 = dividend >> 1;
    u64 ignored = 0;
    u64 estimate = divide_128_by_64(static_cast<u64>(u1 >> 64), static_cast<u64>(u1), v1, ignored);
    u128 quotient = (static_cast<u128>(estimate) << shift) >> 63;
    if (quotient != 0) {
        quotient -= 1;
    }
    u128 remainder = dividend - quotient * divisor;
    if (remainder >= divisor) {
        quotient += 1;
        remainder -= divisor;
    }
    division.quotient = quotient;
    division.remainder = remainder;
    return division;
}

} // namespace mir::core
