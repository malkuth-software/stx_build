// MIR.Core module 8, `number`: floating values to and from text. See
// number.hpp for every contract.
//
// Parsing checks the literal whole, then reads its significand once.
// Hexadecimal literals are exact in binary and round once through
// round_pack. Decimal literals take, in order: exact range decisions (a
// value certainly beyond the format's overflow threshold or below half its
// smallest subnormal needs no arithmetic); an exact small path (up to 19
// digits times 5^q < 2^64 is an exact 128-bit product); for binary16,
// binary32 and binary64 under nearest_even the Eisel-Lemire path over a
// compile-time table of truncated 128-bit powers of five, which proves its
// own result or declines; and otherwise the exact method on BigInts. Every
// path ends in the same rounding routine as the arithmetic.
//
// Printing is exact on BigInts throughout: Burger and Dybvig's free-format
// algorithm for the shortest form, exact division for a requested number of
// digits, and bit extraction for the hexadecimal form.

#include "mir/core/number.hpp"

#include "number_internal.hpp"

namespace mir::core {

namespace {

using number_internal::FormatParameters;
using number_internal::Kind;
using number_internal::Unpacked;
using number_internal::decode;
using number_internal::format_parameters;
using number_internal::round_pack;

constexpr u128 top_bit = u128{1} << 127;

u32 leading_zeros_128(u128 value) {
    u64 high = static_cast<u64>(value >> 64);
    if (high != 0) {
        return leading_zeros(high);
    }
    u32 count = 64 + leading_zeros(static_cast<u64>(value));
    return count;
}

u32 bit_length_128(u128 value) {
    return 128 - leading_zeros_128(value);
}

// ---- Powers of five ---------------------------------------------------------------

// For every q in [power_minimum, power_maximum]: T, the top 128 bits of 5^q
// truncated, and b = floor(log2 5^q), so that 5^q lies in
// [T * 2^(b - 127), (T + 1) * 2^(b - 127)). The range is the binary64 range
// of Lemire's table. Generated at compile time by exact integer arithmetic
// on 32-bit limbs: 5^q by repeated multiplication for q >= 0, and
// floor(2^1024 / 5^k) by repeated exact division for q = -k (the floor of a
// floor quotient is the floor of the whole quotient), whose top 128 bits
// are floor(2^N / 5^k) for the N that normalizes them.
constexpr i32 power_minimum = -342;
constexpr i32 power_maximum = 308;
constexpr u32 power_count = static_cast<u32>(power_maximum - power_minimum + 1);

struct PowerTable {
    u128 significand[power_count];
    i32 exponent[power_count];
};

constexpr u32 leading_zeros_32(u32 value) {
    return static_cast<u32>(__builtin_clzll(value)) - 32;
}

// The top 128 bits of limbs[0..count) (top limb nonzero), shifted left when
// the value is shorter, and the value's bit length.
constexpr void top_bits(const u32* limbs, u32 count, u128& top, u32& length) {
    u32 t = count - 1;
    u32 l = 32 - leading_zeros_32(limbs[t]);
    length = 32 * t + l;
    u128 value = static_cast<u128>(limbs[t]) << (128 - l);
    if (t >= 1) {
        value = value | (static_cast<u128>(limbs[t - 1]) << (96 - l));
    }
    if (t >= 2) {
        value = value | (static_cast<u128>(limbs[t - 2]) << (64 - l));
    }
    if (t >= 3) {
        value = value | (static_cast<u128>(limbs[t - 3]) << (32 - l));
    }
    if (t >= 4) {
        value = value | static_cast<u128>(static_cast<u64>(limbs[t - 4]) >> l);
    }
    top = value;
}

constexpr PowerTable make_power_table() {
    PowerTable table = {};
    u32 power[25] = {};
    power[0] = 1;
    u32 count = 1;
    for (i32 q = 0; q <= power_maximum; q += 1) {
        if (q > 0) {
            u64 carry = 0;
            for (u32 i = 0; i < count; i += 1) {
                u64 product = static_cast<u64>(power[i]) * 5 + carry;
                power[i] = static_cast<u32>(product);
                carry = product >> 32;
            }
            if (carry != 0) {
                power[count] = static_cast<u32>(carry);
                count += 1;
            }
        }
        u128 top = 0;
        u32 length = 0;
        top_bits(power, count, top, length);
        u32 index = static_cast<u32>(q - power_minimum);
        table.significand[index] = top;
        table.exponent[index] = static_cast<i32>(length) - 1;
    }
    u32 reciprocal[33] = {};
    reciprocal[32] = 1; // 2^1024
    count = 33;
    for (i32 k = 1; k <= -power_minimum; k += 1) {
        u64 remainder = 0;
        u32 i = count;
        while (i > 0) {
            i -= 1;
            u64 current = (remainder << 32) | reciprocal[i];
            reciprocal[i] = static_cast<u32>(current / 5);
            remainder = current % 5;
        }
        while (count > 0 && reciprocal[count - 1] == 0) {
            count -= 1;
        }
        u128 top = 0;
        u32 length = 0;
        top_bits(reciprocal, count, top, length);
        u32 index = static_cast<u32>(-k - power_minimum);
        table.significand[index] = top;
        table.exponent[index] = static_cast<i32>(length) - 1 - 1024;
    }
    return table;
}

constexpr PowerTable powers_of_five = make_power_table();

constexpr u128 one_fifth_significand = (u128{0xCCCCCCCCCCCCCCCC} << 64) | 0xCCCCCCCCCCCCCCCC;
static_assert(powers_of_five.significand[0 - power_minimum] == top_bit && powers_of_five.exponent[0 - power_minimum] == 0, "5^0");
static_assert(powers_of_five.significand[1 - power_minimum] == (u128{5} << 125) && powers_of_five.exponent[1 - power_minimum] == 2, "5^1");
static_assert(powers_of_five.significand[-1 - power_minimum] == one_fifth_significand, "5^-1 = 1.6 * 2^-3");
static_assert(powers_of_five.exponent[-1 - power_minimum] == -3, "5^-1 = 1.6 * 2^-3");
static_assert(powers_of_five.exponent[power_maximum - power_minimum] == 715, "5^308 has 716 bits");

// ---- BigInt helpers ------------------------------------------------------------------

BigInt must(Result<BigInt> result) {
    require(result.status == Status::ok, MIR_SITE);
    return result.value;
}

BigInt big_times_small(Arena& arena, BigInt a, u64 factor) {
    return must(big_mul(arena, a, big_from_u64(arena, factor)));
}

BigInt big_plus(Arena& arena, BigInt a, BigInt b) {
    return must(big_add(arena, a, b));
}

BigInt big_shifted(Arena& arena, BigInt a, u32 bits) {
    return must(big_shift_left(arena, a, bits));
}

BigInt big_from_u128(Arena& arena, u128 value) {
    FixedInt fixed = {value, 128};
    return big_from_fixed(arena, fixed, Interpret::as_unsigned);
}

// 10^k by binary powering.
BigInt big_power_of_ten(Arena& arena, u32 k) {
    BigInt result = big_from_u64(arena, 1);
    BigInt base = big_from_u64(arena, 10);
    u32 rest = k;
    while (rest != 0) {
        if ((rest & 1) != 0) {
            result = must(big_mul(arena, result, base));
        }
        rest = rest >> 1;
        if (rest != 0) {
            base = must(big_mul(arena, base, base));
        }
    }
    return result;
}

u32 big_bit_length(BigInt a) {
    if (a.count == 0) {
        return 0;
    }
    u32 length = 64 * (a.count - 1) + 64 - leading_zeros(a.limbs[a.count - 1]);
    return length;
}

// The value of a BigInt known to fit in 128 bits.
u128 big_to_u128(BigInt a) {
    require(a.count <= 2, MIR_SITE);
    u128 value = 0;
    if (a.count >= 1) {
        value = a.limbs[0];
    }
    if (a.count == 2) {
        value = value | (static_cast<u128>(a.limbs[1]) << 64);
    }
    return value;
}

// Whether any of the low `bits` bits of a is set.
bool low_bits_nonzero(BigInt a, u32 bits) {
    u32 whole = bits / 64;
    for (u32 i = 0; i < whole && i < a.count; i += 1) {
        if (a.limbs[i] != 0) {
            return true;
        }
    }
    u32 part = bits % 64;
    if (part != 0 && whole < a.count) {
        u64 mask = (u64{1} << part) - 1;
        if ((a.limbs[whole] & mask) != 0) {
            return true;
        }
    }
    return false;
}

// ---- Rounding of exact values -------------------------------------------------------------

i32 clamp_exponent(i64 exponent) {
    constexpr i64 bound = i64{1} << 24;
    if (exponent > bound) {
        return static_cast<i32>(bound);
    }
    if (exponent < -bound) {
        return static_cast<i32>(-bound);
    }
    return static_cast<i32>(exponent);
}

// The positive integer N rounded into the format: its top 128 bits and a
// sticky bit for the rest.
FloatResult round_integer(Arena& arena, BigInt n, FloatFormat format, Rounding rounding, const FloatRules& rules) {
    u32 length = big_bit_length(n);
    u128 significand = 0;
    if (length <= 128) {
        significand = big_to_u128(n) << (128 - length);
    } else {
        u32 drop = length - 128;
        significand = big_to_u128(big_shift_right(arena, n, drop));
        if (low_bits_nonzero(n, drop)) {
            significand = significand | 1;
        }
    }
    return round_pack(format, false, clamp_exponent(static_cast<i64>(length) - 1), significand, rounding, rules);
}

// The positive ratio N / D rounded into the format: N or D is scaled by a
// power of two so that the quotient has p + 2 or p + 3 bits, and the
// remainder becomes the sticky bit; exact for every mode.
FloatResult round_ratio(Arena& arena, BigInt n, BigInt d, FloatFormat format, Rounding rounding, const FloatRules& rules) {
    const FormatParameters& f = format_parameters(format);
    i64 shift = static_cast<i64>(f.precision) + 3 - (static_cast<i64>(big_bit_length(n)) - static_cast<i64>(big_bit_length(d)));
    BigInt numerator = n;
    BigInt denominator = d;
    if (shift > 0) {
        numerator = big_shifted(arena, n, static_cast<u32>(shift));
    } else if (shift < 0) {
        denominator = big_shifted(arena, d, static_cast<u32>(-shift));
    }
    Result<BigDivision> division = big_divide(arena, numerator, denominator);
    require(division.status == Status::ok, MIR_SITE);
    u128 quotient = big_to_u128(division.value.quotient);
    u32 length = bit_length_128(quotient);
    u128 significand = quotient << (128 - length);
    if (division.value.remainder.count != 0) {
        significand = significand | 1;
    }
    i64 exponent = static_cast<i64>(length) - 1 - shift;
    return round_pack(format, false, clamp_exponent(exponent), significand, rounding, rules);
}

// ---- Literal syntax --------------------------------------------------------------------------

constexpr i64 exponent_cap = i64{1} << 40;

u32 hex_value(u8 c) {
    if (c >= '0' && c <= '9') {
        return static_cast<u32>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return static_cast<u32>(c - 'a' + 10);
    }
    if (c >= 'A' && c <= 'F') {
        return static_cast<u32>(c - 'A' + 10);
    }
    return 16;
}

bool is_digit_of(u8 c, bool hexadecimal) {
    if (hexadecimal) {
        return hex_value(c) < 16;
    }
    return c >= '0' && c <= '9';
}

// A digit sequence text[begin, end) with `digits` digits; apostrophes only
// between two digits.
struct DigitRun {
    usize begin;
    usize end;
    usize digits;
};

bool scan_run(Bytes text, usize& position, bool hexadecimal, DigitRun& run) {
    run.begin = position;
    run.digits = 0;
    while (position < text.count) {
        u8 c = text[position];
        if (is_digit_of(c, hexadecimal)) {
            run.digits += 1;
            position += 1;
            continue;
        }
        if (c == '\'') {
            bool before = run.digits > 0 && is_digit_of(text[position - 1], hexadecimal);
            bool after = position + 1 < text.count && is_digit_of(text[position + 1], hexadecimal);
            if (!before || !after) {
                return false;
            }
            position += 1;
            continue;
        }
        break;
    }
    run.end = position;
    return true;
}

// The literal's parts; `exponent` is the explicit exponent saturated at
// +-exponent_cap (decimal for decimal literals, binary for hexadecimal).
struct Literal {
    bool hexadecimal;
    DigitRun whole;
    DigitRun fraction;
    i64 exponent;
};

bool scan_literal(Bytes text, Literal& literal) {
    Literal parsed = {};
    usize position = 0;
    if (text.count >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        parsed.hexadecimal = true;
        position = 2;
    }
    if (!scan_run(text, position, parsed.hexadecimal, parsed.whole)) {
        return false;
    }
    DigitRun none = {position, position, 0};
    parsed.fraction = none;
    if (position < text.count && text[position] == '.') {
        position += 1;
        if (!scan_run(text, position, parsed.hexadecimal, parsed.fraction)) {
            return false;
        }
    }
    if (parsed.whole.digits + parsed.fraction.digits == 0) {
        return false;
    }
    bool has_exponent = false;
    if (position < text.count) {
        u8 c = text[position];
        has_exponent = parsed.hexadecimal ? (c == 'p' || c == 'P') : (c == 'e' || c == 'E');
    }
    if (parsed.hexadecimal && !has_exponent) {
        return false;
    }
    if (has_exponent) {
        position += 1;
        bool negative = false;
        if (position < text.count && (text[position] == '+' || text[position] == '-')) {
            negative = text[position] == '-';
            position += 1;
        }
        DigitRun digits = {};
        if (!scan_run(text, position, false, digits) || digits.digits == 0) {
            return false;
        }
        i64 value = 0;
        for (usize i = digits.begin; i < digits.end; i += 1) {
            u8 c = text[i];
            if (c == '\'') {
                continue;
            }
            if (value < exponent_cap) {
                value = value * 10 + static_cast<i64>(c - '0');
            }
        }
        if (value > exponent_cap) {
            value = exponent_cap;
        }
        parsed.exponent = negative ? -value : value;
    }
    if (position != text.count) {
        return false;
    }
    literal = parsed;
    return true;
}

// The digits of the whole part then the fraction, separators skipped.
struct DigitCursor {
    Bytes text;
    DigitRun runs[2];
    u32 run;
    usize position;
    bool hexadecimal;
};

DigitCursor digit_cursor(Bytes text, const Literal& literal) {
    DigitCursor cursor = {text, {literal.whole, literal.fraction}, 0, literal.whole.begin, literal.hexadecimal};
    return cursor;
}

bool next_digit(DigitCursor& cursor, u32& digit) {
    while (cursor.run < 2) {
        const DigitRun& run = cursor.runs[cursor.run];
        if (cursor.position < run.begin) {
            cursor.position = run.begin;
        }
        while (cursor.position < run.end) {
            u8 c = cursor.text[cursor.position];
            cursor.position += 1;
            if (c != '\'') {
                digit = hex_value(c);
                return true;
            }
        }
        cursor.run += 1;
    }
    return false;
}

// Where the significant digits are: indices (in the digit sequence) of the
// first and last nonzero digits.
struct Significant {
    bool zero;
    usize first;
    usize last;
};

Significant find_significant(Bytes text, const Literal& literal) {
    Significant found = {true, 0, 0};
    DigitCursor cursor = digit_cursor(text, literal);
    u32 digit = 0;
    usize index = 0;
    while (next_digit(cursor, digit)) {
        if (digit != 0) {
            if (found.zero) {
                found.first = index;
                found.zero = false;
            }
            found.last = index;
        }
        index += 1;
    }
    return found;
}

// ---- Hexadecimal literals ----------------------------------------------------------------------

// The first 16 significant hex digits in a u64 and a sticky bit for the
// rest; the value is H * 2^X with X counting the dropped and fractional
// digits and the binary exponent.
FloatResult parse_hexadecimal(Bytes text, const Literal& literal, FloatFormat format, Rounding rounding, const FloatRules& rules) {
    Significant significant = find_significant(text, literal);
    if (significant.zero) {
        FloatResult zero = {{0, format}, {0}};
        return zero;
    }
    DigitCursor cursor = digit_cursor(text, literal);
    u32 digit = 0;
    usize index = 0;
    u64 kept = 0;
    usize kept_digits = 0;
    bool sticky = false;
    while (next_digit(cursor, digit)) {
        if (index >= significant.first) {
            if (kept_digits < 16) {
                kept = (kept << 4) | digit;
                kept_digits += 1;
            } else if (digit != 0) {
                sticky = true;
            }
        }
        index += 1;
    }
    usize total = literal.whole.digits + literal.fraction.digits;
    i64 dropped = static_cast<i64>(total - significant.first - kept_digits);
    i64 binary = 4 * (dropped - static_cast<i64>(literal.fraction.digits)) + literal.exponent;
    u32 length = 64 - leading_zeros(kept);
    u128 significand = static_cast<u128>(kept) << (128 - length);
    if (sticky) {
        significand = significand | 1;
    }
    i64 exponent = static_cast<i64>(length) - 1 + binary;
    return round_pack(format, false, clamp_exponent(exponent), significand, rounding, rules);
}

// ---- Decimal literals ----------------------------------------------------------------------------

// The most significant decimal digits that can matter: every rounding
// boundary of the format (a representable value or a midpoint) has a finite
// decimal expansion of at most about (bias + p) * log10(5) + (p + 1) *
// log10(2) significant digits. Beyond that many digits, a truncated nonzero
// tail sits strictly inside a gap between consecutive multiples of the last
// kept place, which holds no boundary, so the value rounds as the kept
// digits followed by a 5.
constexpr u32 decimal_keep[5] = {40, 160, 800, 11700, 11700};

// Eisel-Lemire (Lemire, "Number Parsing at a Gigabyte per Second", 2021):
// w * 5^q with the normalized w multiplied by T, the truncated 128-bit 5^q.
// The exact product w * 5^q * 2^(127 - b) lies in [w * T, w * T + w), so
// when the low 64 bits L of w * T do not carry on adding w, the top 128
// bits H are exact and the exact low part lies in [L, L + w). The rounding
// is then decided unless every bit below the guard of H and L are all zero
// (an exact or exactly halfway product cannot be told from a hair above
// it): the path declines and the exact method runs.
bool eisel_lemire(u64 w, i64 q, FloatFormat format, const FloatRules& rules, FloatResult& result) {
    if (q < power_minimum || q > power_maximum) {
        return false;
    }
    const FormatParameters& f = format_parameters(format);
    u32 index = static_cast<u32>(q - power_minimum);
    u128 t = powers_of_five.significand[index];
    i32 b = powers_of_five.exponent[index];
    u32 lz = leading_zeros(w);
    u64 wn = w << lz;
    u128 high_part = static_cast<u128>(wn) * static_cast<u64>(t >> 64);
    u128 low_part = static_cast<u128>(wn) * static_cast<u64>(t);
    u64 low = static_cast<u64>(low_part);
    u128 h = high_part + (low_part >> 64);
    u64 ignored = 0;
    if (__builtin_add_overflow(low, wn, &ignored)) {
        return false;
    }
    i64 exponent = 64 + q + b - static_cast<i64>(lz);
    if ((h & top_bit) == 0) {
        h = h << 1;
        exponent -= 1;
    }
    u128 below_guard = h & ((u128{1} << (127 - f.precision)) - 1);
    if (below_guard == 0 && low == 0) {
        return false;
    }
    if (low != 0) {
        h = h | 1;
    }
    result = round_pack(format, false, clamp_exponent(exponent), h, Rounding::nearest_even, rules);
    return true;
}

// The significant digits first..last (at most `keep`, then a 5 for a
// nonzero tail) as a BigInt, 19 at a time; `exponent` is that of the last
// digit placed.
BigInt significand_digits(Arena& arena, Bytes text, const Literal& literal, const Significant& significant, u32 keep,
                          i64 last_exponent, i64& exponent) {
    usize count = significant.last - significant.first + 1;
    bool truncated = count > keep;
    usize take = truncated ? keep : count;
    BigInt value = big_zero();
    DigitCursor cursor = digit_cursor(text, literal);
    u32 digit = 0;
    usize index = 0;
    usize taken = 0;
    u64 chunk = 0;
    u32 chunk_digits = 0;
    u64 scale = 1;
    while (taken < take && next_digit(cursor, digit)) {
        if (index >= significant.first) {
            chunk = chunk * 10 + digit;
            scale = scale * 10;
            chunk_digits += 1;
            taken += 1;
            if (chunk_digits == 19 || taken == take) {
                value = big_plus(arena, big_times_small(arena, value, scale), big_from_u64(arena, chunk));
                chunk = 0;
                chunk_digits = 0;
                scale = 1;
            }
        }
        index += 1;
    }
    exponent = last_exponent + static_cast<i64>(count - take);
    if (truncated) {
        value = big_plus(arena, big_times_small(arena, value, 10), big_from_u64(arena, 5));
        exponent -= 1;
    }
    return value;
}

FloatResult parse_decimal(Bytes text, const Literal& literal, FloatFormat format, Rounding rounding, const FloatRules& rules,
                          Arena& scratch) {
    const FormatParameters& f = format_parameters(format);
    Significant significant = find_significant(text, literal);
    if (significant.zero) {
        FloatResult zero = {{0, format}, {0}};
        return zero;
    }
    // value = S * 10^e_last with S the n significant digits.
    i64 n = static_cast<i64>(significant.last - significant.first + 1);
    i64 e_last = literal.exponent + static_cast<i64>(literal.whole.digits) - 1 - static_cast<i64>(significant.last);
    i64 leading = e_last + n - 1; // 10^leading <= value < 10^(leading + 1)
    i32 emin = 1 - f.bias;
    i32 emax = f.bias;
    i64 p = f.precision;
    // value >= 10^leading > 2^(emax + 1): overflow in every mode's sense.
    i64 overflow_decimal = (static_cast<i64>(emax) + 1) * 30103 / 100000 + 2;
    if (leading > overflow_decimal) {
        return round_pack(format, false, emax + 1, top_bit | 1, rounding, rules);
    }
    // value < 10^(leading + 1) < 2^(emin - p - 1), below half the smallest
    // subnormal.
    i64 underflow_decimal = -((p - emin + 1) * 30103 / 100000) - 3;
    if (leading + 1 <= underflow_decimal) {
        return round_pack(format, false, emin - static_cast<i32>(p) - 8, top_bit | 1, rounding, rules);
    }
    u64 w = 0;
    if (n <= 19) {
        DigitCursor cursor = digit_cursor(text, literal);
        u32 digit = 0;
        usize index = 0;
        while (index <= significant.last && next_digit(cursor, digit)) {
            if (index >= significant.first) {
                w = w * 10 + digit;
            }
            index += 1;
        }
        // Exact: w * 5^q * 2^q with 5^q < 2^64.
        if (e_last >= 0 && e_last <= 27) {
            u64 five = 1;
            for (i64 i = 0; i < e_last; i += 1) {
                five *= 5;
            }
            u128 product = static_cast<u128>(w) * five;
            u32 length = bit_length_128(product);
            u128 significand = product << (128 - length);
            i64 exponent = static_cast<i64>(length) - 1 + e_last;
            return round_pack(format, false, clamp_exponent(exponent), significand, rounding, rules);
        }
        bool fast_format = format == FloatFormat::binary16 || format == FloatFormat::binary32 || format == FloatFormat::binary64;
        if (fast_format && rounding == Rounding::nearest_even) {
            FloatResult fast = {};
            if (eisel_lemire(w, e_last, format, rules, fast)) {
                return fast;
            }
        }
    }
    ArenaMark mark = scratch.mark();
    i64 exponent = 0;
    BigInt digits = significand_digits(scratch, text, literal, significant, decimal_keep[static_cast<u32>(format)], e_last, exponent);
    FloatResult result = {};
    if (exponent >= 0) {
        BigInt value = must(big_mul(scratch, digits, big_power_of_ten(scratch, static_cast<u32>(exponent))));
        result = round_integer(scratch, value, format, rounding, rules);
    } else {
        BigInt denominator = big_power_of_ten(scratch, static_cast<u32>(-exponent));
        result = round_ratio(scratch, digits, denominator, format, rounding, rules);
    }
    scratch.release_to(mark);
    return result;
}

// ---- Printing helpers ----------------------------------------------------------------------------

void write_text(Writer& out, const char* text) {
    usize count = 0;
    while (text[count] != 0) {
        count += 1;
    }
    Text bytes = {reinterpret_cast<const u8*>(text), count};
    out.bytes(bytes);
}

void write_hex_128(Writer& out, u128 value) {
    u64 high = static_cast<u64>(value >> 64);
    if (high != 0) {
        out.hexadecimal(high, 0, '0');
        out.hexadecimal(static_cast<u64>(value), 16, '0');
        return;
    }
    out.hexadecimal(static_cast<u64>(value), 0, '0');
}

void write_exponent(Writer& out, u8 marker, i64 exponent, u32 width) {
    out.byte(marker);
    out.byte(exponent < 0 ? static_cast<u8>('-') : static_cast<u8>('+'));
    u64 magnitude = exponent < 0 ? static_cast<u64>(-exponent) : static_cast<u64>(exponent);
    out.decimal_padded(magnitude, width, '0');
}

// NaNs, infinities and x87 invalid encodings; false for a number.
bool write_special(Float value, Writer& out) {
    const FormatParameters& f = format_parameters(value.format);
    FloatClass kind = float_class(value);
    bool negative = ((value.bits >> (f.width - 1)) & 1) != 0;
    if (kind == FloatClass::invalid_encoding) {
        write_text(out, "invalid(0x");
        out.hexadecimal(static_cast<u64>(value.bits >> 64), 4, '0');
        out.hexadecimal(static_cast<u64>(value.bits), 16, '0');
        out.byte(')');
        return true;
    }
    if (kind == FloatClass::positive_infinity || kind == FloatClass::negative_infinity) {
        write_text(out, negative ? "-inf" : "inf");
        return true;
    }
    if (kind == FloatClass::quiet_nan || kind == FloatClass::signaling_nan) {
        if (negative) {
            out.byte('-');
        }
        write_text(out, kind == FloatClass::signaling_nan ? "snan" : "nan");
        u128 payload = value.bits & ((u128{1} << (f.precision - 2)) - 1);
        if (payload != 0) {
            write_text(out, "(0x");
            write_hex_128(out, payload);
            out.byte(')');
        }
        return true;
    }
    return false;
}

// A finite nonzero value as f * 2^e with f the integer significand on the
// format's grid, and whether its lower neighbour is half as far as its
// upper one (f a power of two above the smallest normal).
struct ExactValue {
    bool negative;
    u128 f;
    i32 e;
    bool lower_gap_half;
};

ExactValue exact_value(Float value) {
    const FormatParameters& f = format_parameters(value.format);
    Unpacked u = decode(value, X87Noncanonical::pseudo_denormal_value);
    require(u.kind == Kind::finite, MIR_SITE);
    u32 p = f.precision;
    i32 emin = 1 - f.bias;
    u128 m = u.significand >> (128 - p);
    ExactValue exact = {u.negative, m, u.exponent - static_cast<i32>(p - 1), false};
    if (u.exponent < emin) {
        exact.f = m >> static_cast<u32>(emin - u.exponent);
        exact.e = emin - static_cast<i32>(p - 1);
    }
    exact.lower_gap_half = exact.f == (u128{1} << (p - 1)) && u.exponent > emin;
    return exact;
}

// floor(x * 30103 / 100000), an estimate of floor(x * log10(2)) within one.
i64 decimal_estimate(i64 binary_exponent) {
    i64 scaled = binary_exponent * 30103;
    i64 quotient = scaled / 100000;
    if (scaled < 0 && quotient * 100000 != scaled) {
        quotient -= 1;
    }
    return quotient;
}

bool is_zero_class(FloatClass kind) {
    return kind == FloatClass::positive_zero || kind == FloatClass::negative_zero;
}

constexpr u32 shortest_digit_capacity = 64;

} // namespace

// ---- Parsing ---------------------------------------------------------------------------------------

Result<FloatResult> float_parse(Bytes text, FloatFormat format, Rounding rounding, const FloatRules& rules, Arena& scratch) {
    (void)format_parameters(format); // traps for a format outside the enumeration
    Literal literal = {};
    if (!scan_literal(text, literal)) {
        FloatResult zero = {{0, format}, {0}};
        return failure(Status::invalid, zero);
    }
    if (literal.hexadecimal) {
        return success(parse_hexadecimal(text, literal, format, rounding, rules));
    }
    return success(parse_decimal(text, literal, format, rounding, rules, scratch));
}

// ---- Shortest -------------------------------------------------------------------------------------

// Burger and Dybvig, "Printing Floating-Point Numbers Quickly and
// Accurately", PLDI 1996, free-format algorithm with exact integers: v =
// r / s, the upper and lower half-gaps m+ / s and m- / s; the interval of
// values that read back to v under nearest-even is closed when f is even.
// k is the least integer with high < 10^k (closed) or high <= 10^k (open);
// each step yields the next digit d of the scaled r and stops when the rest
// may be dropped (low reached) or rounded up (high reached), choosing the
// nearer of d and d + 1 when both are possible, ties to the even digit.
void float_print_shortest(Float value, Writer& out, Arena& scratch) {
    if (write_special(value, out)) {
        return;
    }
    const FormatParameters& f = format_parameters(value.format);
    bool negative = ((value.bits >> (f.width - 1)) & 1) != 0;
    if (is_zero_class(float_class(value))) {
        write_text(out, negative ? "-0e+00" : "0e+00");
        return;
    }
    ArenaMark mark = scratch.mark();
    ExactValue exact = exact_value(value);
    bool closed = (exact.f & 1) == 0;
    BigInt r = big_zero();
    BigInt s = big_zero();
    BigInt m_plus = big_zero();
    BigInt m_minus = big_zero();
    BigInt f_big = big_from_u128(scratch, exact.f);
    if (exact.e >= 0) {
        BigInt be = big_shifted(scratch, big_from_u64(scratch, 1), static_cast<u32>(exact.e));
        if (!exact.lower_gap_half) {
            r = big_shifted(scratch, must(big_mul(scratch, f_big, be)), 1);
            s = big_from_u64(scratch, 2);
            m_plus = be;
            m_minus = be;
        } else {
            r = big_shifted(scratch, must(big_mul(scratch, f_big, be)), 2);
            s = big_from_u64(scratch, 4);
            m_plus = big_shifted(scratch, be, 1);
            m_minus = be;
        }
    } else {
        if (!exact.lower_gap_half) {
            r = big_shifted(scratch, f_big, 1);
            s = big_shifted(scratch, big_from_u64(scratch, 1), static_cast<u32>(1 - exact.e));
            m_plus = big_from_u64(scratch, 1);
            m_minus = big_from_u64(scratch, 1);
        } else {
            r = big_shifted(scratch, f_big, 2);
            s = big_shifted(scratch, big_from_u64(scratch, 1), static_cast<u32>(2 - exact.e));
            m_plus = big_from_u64(scratch, 2);
            m_minus = big_from_u64(scratch, 1);
        }
    }
    i64 binary_exponent = static_cast<i64>(exact.e) + static_cast<i64>(bit_length_128(exact.f)) - 1;
    i64 k = decimal_estimate(binary_exponent) + 1;
    if (k >= 0) {
        s = must(big_mul(scratch, s, big_power_of_ten(scratch, static_cast<u32>(k))));
    } else {
        BigInt scale = big_power_of_ten(scratch, static_cast<u32>(-k));
        r = must(big_mul(scratch, r, scale));
        m_plus = must(big_mul(scratch, m_plus, scale));
        m_minus = must(big_mul(scratch, m_minus, scale));
    }
    // Fix k up from either side.
    while (true) {
        i32 order = big_compare(big_plus(scratch, r, m_plus), s);
        if (closed ? order < 0 : order <= 0) {
            break;
        }
        s = big_times_small(scratch, s, 10);
        k += 1;
    }
    while (true) {
        i32 order = big_compare(big_times_small(scratch, big_plus(scratch, r, m_plus), 10), s);
        if (closed ? order >= 0 : order > 0) {
            break;
        }
        r = big_times_small(scratch, r, 10);
        m_plus = big_times_small(scratch, m_plus, 10);
        m_minus = big_times_small(scratch, m_minus, 10);
        k -= 1;
    }
    u8 digits[shortest_digit_capacity];
    u32 count = 0;
    while (true) {
        r = big_times_small(scratch, r, 10);
        m_plus = big_times_small(scratch, m_plus, 10);
        m_minus = big_times_small(scratch, m_minus, 10);
        Result<BigDivision> step = big_divide(scratch, r, s);
        require(step.status == Status::ok, MIR_SITE);
        u32 d = static_cast<u32>(big_to_u128(step.value.quotient));
        r = step.value.remainder;
        i32 low_order = big_compare(r, m_minus);
        i32 high_order = big_compare(big_plus(scratch, r, m_plus), s);
        bool low_reached = closed ? low_order <= 0 : low_order < 0;
        bool high_reached = closed ? high_order >= 0 : high_order > 0;
        require(count < shortest_digit_capacity, MIR_SITE);
        if (!low_reached && !high_reached) {
            digits[count] = static_cast<u8>(d);
            count += 1;
            continue;
        }
        u32 last = d;
        if (!low_reached && high_reached) {
            last = d + 1;
        } else if (low_reached && high_reached) {
            i32 half = big_compare(big_shifted(scratch, r, 1), s);
            if (half > 0 || (half == 0 && (d & 1) != 0)) {
                last = d + 1;
            }
        }
        digits[count] = static_cast<u8>(last);
        count += 1;
        break;
    }
    // A last digit of 10 carries (not reached when k is exact; kept for safety).
    u32 i = count;
    while (i > 0 && digits[i - 1] == 10) {
        digits[i - 1] = 0;
        i -= 1;
        if (i > 0) {
            digits[i - 1] += 1;
        }
    }
    if (i == 0) {
        digits[0] = 1;
        count = 1;
        k += 1;
    }
    while (count > 1 && digits[count - 1] == 0) {
        count -= 1;
    }
    if (negative) {
        out.byte('-');
    }
    out.byte(static_cast<u8>('0' + digits[0]));
    if (count > 1) {
        out.byte('.');
        for (u32 j = 1; j < count; j += 1) {
            out.byte(static_cast<u8>('0' + digits[j]));
        }
    }
    write_exponent(out, 'e', k - 1, 2);
    scratch.release_to(mark);
}

// ---- A requested number of digits -------------------------------------------------------------

// Q = floor(|v| * 10^(digits - k)) with 10^(k-1) <= |v| < 10^k, found from
// an estimate of k corrected until Q has exactly `digits` digits; the
// remainder against the denominator rounds Q under the mode, and a carry to
// 10^digits moves k.
void float_print_digits(Float value, u32 digits, Rounding rounding, Writer& out, Arena& scratch) {
    require(digits >= 1 && digits <= 1000, MIR_SITE);
    if (write_special(value, out)) {
        return;
    }
    const FormatParameters& f = format_parameters(value.format);
    bool negative = ((value.bits >> (f.width - 1)) & 1) != 0;
    if (is_zero_class(float_class(value))) {
        if (negative) {
            out.byte('-');
        }
        out.byte('0');
        if (digits > 1) {
            out.byte('.');
            for (u32 i = 1; i < digits; i += 1) {
                out.byte('0');
            }
        }
        write_text(out, "e+00");
        return;
    }
    ArenaMark mark = scratch.mark();
    ExactValue exact = exact_value(value);
    BigInt base_numerator = big_from_u128(scratch, exact.f);
    BigInt base_denominator = big_from_u64(scratch, 1);
    if (exact.e >= 0) {
        base_numerator = big_shifted(scratch, base_numerator, static_cast<u32>(exact.e));
    } else {
        base_denominator = big_shifted(scratch, base_denominator, static_cast<u32>(-exact.e));
    }
    BigInt upper = big_power_of_ten(scratch, digits);
    BigInt lower = big_power_of_ten(scratch, digits - 1);
    i64 binary_exponent = static_cast<i64>(exact.e) + static_cast<i64>(bit_length_128(exact.f)) - 1;
    i64 k = decimal_estimate(binary_exponent) + 1;
    BigInt quotient = big_zero();
    BigInt remainder = big_zero();
    BigInt denominator = big_zero();
    while (true) {
        i64 t = static_cast<i64>(digits) - k;
        BigInt numerator = base_numerator;
        denominator = base_denominator;
        if (t >= 0) {
            numerator = must(big_mul(scratch, numerator, big_power_of_ten(scratch, static_cast<u32>(t))));
        } else {
            denominator = must(big_mul(scratch, denominator, big_power_of_ten(scratch, static_cast<u32>(-t))));
        }
        Result<BigDivision> division = big_divide(scratch, numerator, denominator);
        require(division.status == Status::ok, MIR_SITE);
        quotient = division.value.quotient;
        remainder = division.value.remainder;
        if (big_compare(quotient, upper) >= 0) {
            k += 1;
            continue;
        }
        if (big_compare(quotient, lower) < 0) {
            k -= 1;
            continue;
        }
        break;
    }
    bool inexact = remainder.count != 0;
    i32 half = big_compare(big_shifted(scratch, remainder, 1), denominator);
    bool odd = quotient.count != 0 && (quotient.limbs[0] & 1) != 0;
    bool up = false;
    switch (rounding) {
    case Rounding::nearest_even:
        up = half > 0 || (half == 0 && odd);
        break;
    case Rounding::nearest_away:
        up = half >= 0 && inexact;
        break;
    case Rounding::toward_zero:
        up = false;
        break;
    case Rounding::upward:
        up = inexact && !negative;
        break;
    case Rounding::downward:
        up = inexact && negative;
        break;
    default:
        trap(Fault::invariant, MIR_SITE);
    }
    if (up) {
        quotient = big_plus(scratch, quotient, big_from_u64(scratch, 1));
        if (big_compare(quotient, upper) == 0) {
            quotient = lower;
            k += 1;
        }
    }
    u8 text[1024];
    MutableBytes storage = {text, sizeof(text)};
    Writer digit_writer = writer_over(storage);
    big_to_decimal(quotient, digit_writer, scratch);
    Text written = digit_writer.written();
    require(!digit_writer.truncated && written.count == digits, MIR_SITE);
    if (negative) {
        out.byte('-');
    }
    out.byte(written[0]);
    if (digits > 1) {
        out.byte('.');
        Text rest = {written.data + 1, written.count - 1};
        out.bytes(rest);
    }
    write_exponent(out, 'e', k - 1, 2);
    scratch.release_to(mark);
}

// ---- Hexadecimal -----------------------------------------------------------------------------------

void float_print_hex(Float value, Writer& out) {
    if (write_special(value, out)) {
        return;
    }
    const FormatParameters& f = format_parameters(value.format);
    bool negative = ((value.bits >> (f.width - 1)) & 1) != 0;
    if (negative) {
        out.byte('-');
    }
    u32 p = f.precision;
    u32 biased = static_cast<u32>(value.bits >> f.exponent_shift) & f.exponent_all_ones;
    u128 fraction = value.bits & ((u128{1} << (p - 1)) - 1);
    if (biased == 0 && fraction == 0) {
        write_text(out, "0x0p+0");
        return;
    }
    i32 emin = 1 - f.bias;
    bool normal = biased != 0;
    i64 exponent = normal ? static_cast<i64>(biased) - f.bias : static_cast<i64>(emin);
    write_text(out, normal ? "0x1" : "0x0");
    u32 hex_digits = (p - 1 + 3) / 4;
    u128 aligned = fraction << (4 * hex_digits - (p - 1));
    u32 used = hex_digits;
    while (used > 0 && ((aligned >> (4 * (hex_digits - used))) & 0xF) == 0) {
        used -= 1;
    }
    if (used > 0) {
        out.byte('.');
        for (u32 i = 0; i < used; i += 1) {
            u32 shift = 4 * (hex_digits - 1 - i);
            u32 nibble = static_cast<u32>((aligned >> shift) & 0xF);
            out.byte(static_cast<u8>(nibble < 10 ? '0' + nibble : 'a' + nibble - 10));
        }
    }
    write_exponent(out, 'p', exponent, 1);
}

} // namespace mir::core
