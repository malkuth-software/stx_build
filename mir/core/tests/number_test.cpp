// Tests of MIR.Core module 8, `number`, first half. References, in order of
// weight: (1) the hardware, through the records mir/core/tools/float_oracle.c
// produced on x86-64 and AArch64, committed under tests/data; (2) Berkeley
// TestFloat's testfloat_gen output, committed as tests/data/testfloat.txt;
// (3) identities that hold exactly, Figueroa's theorem on innocuous double
// rounding, and an exact integer verification of square roots; plus the
// hand-checked hard cases of number_vectors.cpp. Fixed-width integers are
// checked against native 64-bit arithmetic, against 256-bit arithmetic
// written here bit by bit, and against bitwise long division.
//
// Every reference file is read through MIR_TEST_DATA, a string literal the
// build defines as the directory of the data files; a missing or empty file
// is a recorded failure.

#include "mir/core/number.hpp"
#include "mir/core/os.hpp"
#include "mir/core/test.hpp"

#ifndef MIR_TEST_DATA
#error "number_test.cpp needs MIR_TEST_DATA, a string literal naming mir/core/tests/data"
#endif

namespace mir::core {

// Defined in number_vectors.cpp, declared identically there.
struct NumberVector {
    const char* source;
    u8 rules;
    const char* record;
};

extern const Span<const NumberVector> number_vectors;

namespace {

// ---- Shared helpers ---------------------------------------------------------------

struct Generator {
    u64 state;
};

u64 next_value(Generator& generator) {
    generator.state = generator.state * u64{6364136223846793005} + u64{1442695040888963407};
    return generator.state;
}

u128 next_wide(Generator& generator) {
    u128 high = next_value(generator);
    u128 low = next_value(generator);
    return (high << 64) | low;
}

constexpr u128 ones_128 = ~u128{0};

u128 mask_128(u32 width) {
    if (width >= 128) {
        return ones_128;
    }
    return (u128{1} << width) - 1;
}

Text text_of(const char* string) {
    usize count = 0;
    while (string[count] != 0) {
        count += 1;
    }
    Text text = {reinterpret_cast<const u8*>(string), count};
    return text;
}

bool token_is(Text token, const char* expected) {
    Text other = text_of(expected);
    if (token.count != other.count) {
        return false;
    }
    for (usize i = 0; i < token.count; i += 1) {
        if (token[i] != other[i]) {
            return false;
        }
    }
    return true;
}

bool is_space(u8 byte) {
    return byte == ' ' || byte == '\t' || byte == '\r';
}

// The next space-separated token of `line` from `position`; empty at the end.
Text next_token(Text line, usize& position) {
    while (position < line.count && is_space(line[position])) {
        position += 1;
    }
    usize start = position;
    while (position < line.count && !is_space(line[position])) {
        position += 1;
    }
    Text token = {line.data + start, position - start};
    return token;
}

// The next line of `all` from `position`, without its terminator.
bool next_line(Text all, usize& position, Text& line) {
    if (position >= all.count) {
        return false;
    }
    usize start = position;
    while (position < all.count && all[position] != '\n') {
        position += 1;
    }
    Text found = {all.data + start, position - start};
    line = found;
    if (position < all.count) {
        position += 1;
    }
    return true;
}

// Hexadecimal digits, either case, '.' ignored (TestFloat separates the
// halves of wide values with it); at most 32 digits.
bool parse_hex(Text token, u128& value) {
    u128 result = 0;
    u32 digits = 0;
    for (usize i = 0; i < token.count; i += 1) {
        u8 c = token[i];
        u32 digit = 16;
        if (c >= '0' && c <= '9') {
            digit = static_cast<u32>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<u32>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<u32>(c - 'A' + 10);
        } else if (c == '.') {
            continue;
        } else {
            return false;
        }
        result = (result << 4) | digit;
        digits += 1;
    }
    if (digits == 0 || digits > 32) {
        return false;
    }
    value = result;
    return true;
}

bool parse_decimal_small(Text token, u32& value) {
    if (token.count == 0 || token.count > 3) {
        return false;
    }
    u32 result = 0;
    for (usize i = 0; i < token.count; i += 1) {
        u8 c = token[i];
        if (c < '0' || c > '9') {
            return false;
        }
        result = result * 10 + static_cast<u32>(c - '0');
    }
    value = result;
    return true;
}

// A mapped data file; `mapping.bytes` is its content.
struct DataFile {
    os::File file;
    os::Mapping mapping;
};

// Opens and maps `path`; false (nothing left open) if it cannot.
bool load_data(Bytes path, DataFile& data) {
    Result<os::File> opened = os::open(path, os::OpenMode::read);
    if (opened.status != Status::ok) {
        return false;
    }
    data.file = opened.value;
    Result<u64> size = os::size(data.file);
    if (size.status != Status::ok) {
        (void)os::close(data.file);
        return false;
    }
    Result<os::Mapping> mapped = os::map_read(data.file, 0, static_cast<usize>(size.value));
    if (mapped.status != Status::ok) {
        (void)os::close(data.file);
        return false;
    }
    data.mapping = mapped.value;
    return true;
}

void release_data(DataFile& data) {
    (void)os::unmap(data.mapping);
    (void)os::close(data.file);
}

// ---- Fixed-width integers: references -------------------------------------------------

u64 mask_64(u32 width) {
    if (width >= 64) {
        return ~u64{0};
    }
    return (u64{1} << width) - 1;
}

// The w-bit value sign-extended to 128 bits (w <= 64).
u128 sign_extend_128(u64 bits, u32 width) {
    u128 value = bits;
    if (((bits >> (width - 1)) & 1) != 0) {
        value = value | (ones_128 << width);
    }
    return value;
}

i64 sign_extend_64(u64 bits, u32 width) {
    u128 extended = sign_extend_128(bits, width);
    return static_cast<i64>(static_cast<u64>(extended));
}

// Whether the exact result, given modulo 2^128 and known to lie within
// (-2^126, 2^126), is representable in `width` signed bits (width <= 64).
bool fits_signed(u128 exact, u32 width) {
    u64 truncated = static_cast<u64>(exact) & mask_64(width);
    return sign_extend_128(truncated, width) == exact;
}

// Operands for width w <= 64, weighted to the boundaries.
u64 small_operand(Generator& generator, u32 width) {
    u64 mask = mask_64(width);
    u64 sign = u64{1} << (width - 1);
    u64 choice = next_value(generator) >> 60;
    switch (choice) {
    case 0: return 0;
    case 1: return 1 & mask;
    case 2: return 2 & mask;
    case 3: return mask;
    case 4: return (mask - 1) & mask;
    case 5: return sign;
    case 6: return (sign + 1) & mask;
    case 7: return (sign - 1) & mask;
    case 8: return (sign - 2) & mask;
    case 9: return (next_value(generator) >> (next_value(generator) >> 58)) & mask;
    default: return next_value(generator) & mask;
    }
}

FixedInt small_fixed(u64 bits, u32 width) {
    FixedInt value = {bits, width};
    return value;
}

void check_small_pair(u32 width, u64 a, u64 b, u32& mismatches) {
    u64 mask = mask_64(width);
    FixedInt x = small_fixed(a, width);
    FixedInt y = small_fixed(b, width);
    u128 sa = sign_extend_128(a, width);
    u128 sb = sign_extend_128(b, width);
    bool agrees = true;
    agrees = agrees && fixed_add(x, y).bits == ((a + b) & mask);
    agrees = agrees && fixed_sub(x, y).bits == ((a - b) & mask);
    agrees = agrees && fixed_mul(x, y).bits == ((a * b) & mask);
    agrees = agrees && fixed_negate(x).bits == ((u64{0} - a) & mask);
    agrees = agrees && fixed_and(x, y).bits == (a & b);
    agrees = agrees && fixed_or(x, y).bits == (a | b);
    agrees = agrees && fixed_xor(x, y).bits == (a ^ b);
    agrees = agrees && fixed_not(x).bits == (~a & mask);

    // Overflow by the exact results in 128 bits.
    u128 exact_sum = static_cast<u128>(a) + b;
    u128 exact_signed_sum = sa + sb;
    u128 exact_signed_difference = sa - sb;
    u128 exact_product = static_cast<u128>(a) * b;
    u128 exact_signed_product = sa * sb;
    FixedOverflow add_u = fixed_add_overflow(x, y, Interpret::as_unsigned);
    FixedOverflow add_s = fixed_add_overflow(x, y, Interpret::as_signed);
    FixedOverflow sub_u = fixed_sub_overflow(x, y, Interpret::as_unsigned);
    FixedOverflow sub_s = fixed_sub_overflow(x, y, Interpret::as_signed);
    FixedOverflow mul_u = fixed_mul_overflow(x, y, Interpret::as_unsigned);
    FixedOverflow mul_s = fixed_mul_overflow(x, y, Interpret::as_signed);
    agrees = agrees && add_u.overflow == (exact_sum > mask) && add_u.value.bits == ((a + b) & mask);
    agrees = agrees && add_s.overflow == !fits_signed(exact_signed_sum, width) && add_s.value.bits == ((a + b) & mask);
    agrees = agrees && sub_u.overflow == (a < b) && sub_u.value.bits == ((a - b) & mask);
    agrees = agrees && sub_s.overflow == !fits_signed(exact_signed_difference, width);
    agrees = agrees && mul_u.overflow == (exact_product > mask) && mul_u.value.bits == ((a * b) & mask);
    agrees = agrees && mul_s.overflow == !fits_signed(exact_signed_product, width) && mul_s.value.bits == ((a * b) & mask);

    // Comparison.
    i32 unsigned_order = a < b ? -1 : (a > b ? 1 : 0);
    i64 ia = sign_extend_64(a, width);
    i64 ib = sign_extend_64(b, width);
    i32 signed_order = ia < ib ? -1 : (ia > ib ? 1 : 0);
    agrees = agrees && fixed_compare(x, y, Interpret::as_unsigned) == unsigned_order;
    agrees = agrees && fixed_compare(x, y, Interpret::as_signed) == signed_order;

    // Division against native 64-bit division.
    Result<FixedInt> q_u = fixed_divide(x, y, Interpret::as_unsigned);
    Result<FixedInt> r_u = fixed_remainder(x, y, Interpret::as_unsigned);
    Result<FixedInt> q_s = fixed_divide(x, y, Interpret::as_signed);
    Result<FixedInt> r_s = fixed_remainder(x, y, Interpret::as_signed);
    if (b == 0) {
        agrees = agrees && q_u.status == Status::invalid && r_u.status == Status::invalid;
        agrees = agrees && q_s.status == Status::invalid && r_s.status == Status::invalid;
        agrees = agrees && q_u.value.bits == 0 && q_u.value.width == width;
    } else {
        agrees = agrees && q_u.status == Status::ok && q_u.value.bits == a / b;
        agrees = agrees && r_u.status == Status::ok && r_u.value.bits == a % b;
        u64 minimum = u64{1} << (width - 1);
        bool minimum_by_minus_one = a == minimum && b == mask;
        if (minimum_by_minus_one) {
            agrees = agrees && q_s.status == Status::limit && q_s.value.bits == minimum;
            agrees = agrees && r_s.status == Status::limit && r_s.value.bits == 0;
        } else {
            i64 quotient = ia / ib;
            i64 remainder = ia % ib;
            agrees = agrees && q_s.status == Status::ok && q_s.value.bits == (static_cast<u64>(quotient) & mask);
            agrees = agrees && r_s.status == Status::ok && r_s.value.bits == (static_cast<u64>(remainder) & mask);
        }
    }
    if (!agrees) {
        mismatches += 1;
    }
}

void check_small_unary(u32 width, u64 a, u32& mismatches) {
    u64 mask = mask_64(width);
    FixedInt x = small_fixed(a, width);
    i64 ia = sign_extend_64(a, width);
    bool agrees = fixed_to_u64(x) == a && fixed_to_i64(x) == ia;
    agrees = agrees && fixed_from_u64(a, width).bits == a && fixed_from_i64(ia, width).bits == a;
    // Shifts, every count to one past the width.
    for (u32 count = 0; count <= width + 1; count += 1) {
        Result<FixedInt> left = fixed_shift_left(x, count);
        Result<FixedInt> logical = fixed_shift_right(x, count, Interpret::as_unsigned);
        Result<FixedInt> arithmetic = fixed_shift_right(x, count, Interpret::as_signed);
        if (count >= width) {
            agrees = agrees && left.status == Status::invalid && logical.status == Status::invalid && arithmetic.status == Status::invalid;
            continue;
        }
        u64 expected_left = count >= 64 ? 0 : (a << count) & mask;
        u64 expected_logical = a >> count;
        u64 expected_arithmetic = static_cast<u64>(ia >> count) & mask;
        agrees = agrees && left.status == Status::ok && left.value.bits == expected_left;
        agrees = agrees && logical.status == Status::ok && logical.value.bits == expected_logical;
        agrees = agrees && arithmetic.status == Status::ok && arithmetic.value.bits == expected_arithmetic;
    }
    // Counts by bit loops.
    u32 leading = 0;
    while (leading < width && ((a >> (width - 1 - leading)) & 1) == 0) {
        leading += 1;
    }
    u32 trailing = 0;
    while (trailing < width && ((a >> trailing) & 1) == 0) {
        trailing += 1;
    }
    u32 ones = 0;
    for (u32 i = 0; i < width; i += 1) {
        ones += static_cast<u32>((a >> i) & 1);
    }
    agrees = agrees && fixed_leading_zeros(x) == leading && fixed_trailing_zeros(x) == trailing && fixed_population(x) == ones;
    // Extension to every wider width and truncation to every narrower one.
    for (u32 to = width; to <= 128; to += 1) {
        FixedInt zero_extended = fixed_extend(x, to, Interpret::as_unsigned);
        FixedInt sign_extended = fixed_extend(x, to, Interpret::as_signed);
        agrees = agrees && zero_extended.bits == a && zero_extended.width == to;
        agrees = agrees && sign_extended.bits == (sign_extend_128(a, width) & mask_128(to)) && sign_extended.width == to;
    }
    for (u32 to = 1; to <= width; to += 1) {
        FixedInt truncated = fixed_truncate(x, to);
        agrees = agrees && truncated.bits == (a & mask_64(to)) && truncated.width == to;
    }
    if (!agrees) {
        mismatches += 1;
    }
}

// Every width 1..64: the boundary operands paired exhaustively, then
// generated pairs.
void test_fixed_small_widths(Test& test) {
    Generator generator = {0x0B01'0008'0000'0001};
    u32 mismatches = 0;
    for (u32 width = 1; width <= 64; width += 1) {
        u64 mask = mask_64(width);
        u64 sign = u64{1} << (width - 1);
        u64 boundaries[9] = {0, 1 & mask, 2 & mask, mask, (mask - 1) & mask, sign, (sign + 1) & mask, (sign - 1) & mask, (sign - 2) & mask};
        for (u32 i = 0; i < 9; i += 1) {
            check_small_unary(width, boundaries[i], mismatches);
            for (u32 j = 0; j < 9; j += 1) {
                check_small_pair(width, boundaries[i], boundaries[j], mismatches);
            }
        }
        for (u32 round = 0; round < 400; round += 1) {
            u64 a = small_operand(generator, width);
            u64 b = small_operand(generator, width);
            check_small_pair(width, a, b, mismatches);
            if (round < 40) {
                check_small_unary(width, a, mismatches);
            }
        }
    }
    MIR_CHECK(test, mismatches == 0);
}

void test_fixed_bounds(Test& test) {
    for (u32 width = 1; width <= 128; width += 1) {
        u128 all = 0;
        for (u32 i = 0; i < width; i += 1) {
            all = all | (u128{1} << i);
        }
        u128 top = u128{1} << (width - 1);
        MIR_CHECK(test, fixed_zero(width).bits == 0 && fixed_zero(width).width == width);
        MIR_CHECK(test, fixed_minimum(width, Interpret::as_unsigned).bits == 0);
        MIR_CHECK(test, fixed_maximum(width, Interpret::as_unsigned).bits == all);
        MIR_CHECK(test, fixed_minimum(width, Interpret::as_signed).bits == top);
        MIR_CHECK(test, fixed_maximum(width, Interpret::as_signed).bits == (all ^ top));
        MIR_CHECK(test, fixed_from_u128(ones_128, width).bits == all);
        MIR_CHECK(test, fixed_from_i64(-1, width).bits == all);
        MIR_CHECK(test, fixed_from_u64(~u64{0}, width).bits == (all & mask_128(64)));
        FixedInt minimum = fixed_minimum(width, Interpret::as_signed);
        FixedInt minus_one = fixed_from_i64(-1, width);
        Result<FixedInt> quotient = fixed_divide(minimum, minus_one, Interpret::as_signed);
        Result<FixedInt> remainder = fixed_remainder(minimum, minus_one, Interpret::as_signed);
        MIR_CHECK(test, quotient.status == Status::limit && quotient.value.bits == top);
        MIR_CHECK(test, remainder.status == Status::limit && remainder.value.bits == 0);
        MIR_CHECK(test, fixed_leading_zeros(fixed_zero(width)) == width && fixed_trailing_zeros(fixed_zero(width)) == width);
    }
}

// ---- Fixed-width integers, widths 65..128: 256-bit references ----------------------

// A 256-bit two's-complement value as two words.
struct Wide {
    u128 high;
    u128 low;
};

Wide wide_from(u128 bits, u32 width, bool sign_extend) {
    Wide value = {0, bits};
    bool negative = ((bits >> (width - 1)) & 1) != 0;
    if (sign_extend && negative) {
        value.low = bits | ~mask_128(width);
        value.high = ones_128;
    }
    return value;
}

Wide wide_add(Wide x, Wide y) {
    Wide sum = {x.high + y.high, x.low + y.low};
    if (sum.low < x.low) {
        sum.high += 1;
    }
    return sum;
}

Wide wide_negate(Wide x) {
    Wide inverted = {~x.high, ~x.low};
    Wide one = {0, 1};
    return wide_add(inverted, one);
}

// Shift-and-add multiplication, bit by bit, modulo 2^256.
Wide wide_multiply(Wide x, Wide y) {
    Wide product = {0, 0};
    Wide addend = x;
    for (u32 bit = 0; bit < 256; bit += 1) {
        u128 word = bit < 128 ? y.low : y.high;
        if (((word >> (bit % 128)) & 1) != 0) {
            product = wide_add(product, addend);
        }
        Wide doubled = {(addend.high << 1) | (addend.low >> 127), addend.low << 1};
        addend = doubled;
    }
    return product;
}

// Whether the 256-bit value is a `width`-bit value under the interpretation.
bool wide_fits(Wide x, u32 width, bool is_signed) {
    if (!is_signed) {
        return x.high == 0 && (width == 128 || (x.low >> width) == 0);
    }
    u128 truncated = x.low & mask_128(width);
    Wide back = wide_from(truncated, width, true);
    return back.high == x.high && back.low == x.low;
}

u128 wide_operand(Generator& generator, u32 width) {
    u128 mask = mask_128(width);
    u128 sign = u128{1} << (width - 1);
    u64 choice = next_value(generator) >> 60;
    switch (choice) {
    case 0: return 0;
    case 1: return 1;
    case 2: return mask;
    case 3: return mask - 1;
    case 4: return sign;
    case 5: return sign + 1;
    case 6: return sign - 1;
    case 7: return (next_wide(generator) >> (next_value(generator) >> 57)) & mask;
    case 8: return next_value(generator);
    default: return next_wide(generator) & mask;
    }
}

// Bitwise restoring long division, the reference for divide_u128.
U128Division reference_divide(u128 dividend, u128 divisor) {
    u128 quotient = 0;
    u128 remainder = 0;
    for (u32 i = 0; i < 128; i += 1) {
        bool carry = (remainder >> 127) != 0;
        remainder = (remainder << 1) | ((dividend >> (127 - i)) & 1);
        quotient = quotient << 1;
        if (carry || remainder >= divisor) {
            remainder -= divisor;
            quotient = quotient | 1;
        }
    }
    U128Division result = {quotient, remainder};
    return result;
}

void test_fixed_wide_widths(Test& test) {
    Generator generator = {0x0B01'0008'0000'0002};
    u32 mismatches = 0;
    for (u32 width = 65; width <= 128; width += 1) {
        u128 mask = mask_128(width);
        for (u32 round = 0; round < 300; round += 1) {
            u128 a = wide_operand(generator, width);
            u128 b = wide_operand(generator, width);
            FixedInt x = {a, width};
            FixedInt y = {b, width};
            bool agrees = fixed_add(x, y).bits == ((a + b) & mask);
            agrees = agrees && fixed_sub(x, y).bits == ((a - b) & mask);
            agrees = agrees && fixed_mul(x, y).bits == ((a * b) & mask);
            for (u32 s = 0; s < 2; s += 1) {
                bool is_signed = s == 1;
                Interpret interpret = is_signed ? Interpret::as_signed : Interpret::as_unsigned;
                Wide wa = wide_from(a, width, is_signed);
                Wide wb = wide_from(b, width, is_signed);
                Wide sum = wide_add(wa, wb);
                Wide difference = wide_add(wa, wide_negate(wb));
                Wide product = wide_multiply(wa, wb);
                agrees = agrees && fixed_add_overflow(x, y, interpret).overflow == !wide_fits(sum, width, is_signed);
                agrees = agrees && fixed_sub_overflow(x, y, interpret).overflow == !wide_fits(difference, width, is_signed);
                agrees = agrees && fixed_mul_overflow(x, y, interpret).overflow == !wide_fits(product, width, is_signed);
                if (b == 0) {
                    continue;
                }
                // q * b + r == a modulo 2^width, |r| < |b|, r zero or of a's sign.
                Result<FixedInt> q = fixed_divide(x, y, interpret);
                Result<FixedInt> r = fixed_remainder(x, y, interpret);
                bool minimum_by_minus_one = is_signed && a == (u128{1} << (width - 1)) && b == mask;
                if (minimum_by_minus_one) {
                    agrees = agrees && q.status == Status::limit && r.status == Status::limit && r.value.bits == 0;
                    continue;
                }
                agrees = agrees && q.status == Status::ok && r.status == Status::ok;
                agrees = agrees && ((q.value.bits * b + r.value.bits) & mask) == a;
                FixedInt zero = fixed_zero(width);
                if (is_signed) {
                    bool a_negative = fixed_compare(x, zero, Interpret::as_signed) < 0;
                    i32 r_sign = fixed_compare(r.value, zero, Interpret::as_signed);
                    agrees = agrees && (r_sign == 0 || (r_sign < 0) == a_negative);
                    u128 r_magnitude = r_sign < 0 ? (u128{0} - r.value.bits) & mask : r.value.bits;
                    u128 b_magnitude = ((b >> (width - 1)) & 1) != 0 ? (u128{0} - b) & mask : b;
                    agrees = agrees && r_magnitude < b_magnitude;
                } else {
                    agrees = agrees && r.value.bits < b;
                }
            }
            if (!agrees) {
                mismatches += 1;
            }
        }
    }
    MIR_CHECK(test, mismatches == 0);
}

void test_divide_u128(Test& test) {
    constexpr u128 one = 1;
    const u128 dividends[] = {0, 1, 2, (one << 64) - 1, one << 64, (one << 64) + 1, one << 127, ones_128, ones_128 - 1, (one << 96) + 12345};
    const u128 divisors[] = {1, 2, 3, (one << 32) - 1, one << 32, one << 63, (one << 64) - 1, one << 64, (one << 64) + 1, (one << 65) - 1, one << 127, ones_128, ones_128 - 1, 10};
    u32 mismatches = 0;
    for (u32 i = 0; i < sizeof(dividends) / sizeof(dividends[0]); i += 1) {
        for (u32 j = 0; j < sizeof(divisors) / sizeof(divisors[0]); j += 1) {
            U128Division expected = reference_divide(dividends[i], divisors[j]);
            U128Division actual = divide_u128(dividends[i], divisors[j]);
            if (expected.quotient != actual.quotient || expected.remainder != actual.remainder) {
                mismatches += 1;
            }
        }
    }
    Generator generator = {0x0B01'0008'0000'0003};
    for (u32 round = 0; round < 20000; round += 1) {
        u128 dividend = next_wide(generator) >> (next_value(generator) >> 57);
        u128 divisor = next_wide(generator) >> (next_value(generator) >> 57);
        if (divisor == 0) {
            divisor = 1;
        }
        U128Division expected = reference_divide(dividend, divisor);
        U128Division actual = divide_u128(dividend, divisor);
        bool agrees = expected.quotient == actual.quotient && expected.remainder == actual.remainder;
        agrees = agrees && actual.remainder < divisor;
        if (!agrees) {
            mismatches += 1;
        }
    }
    MIR_CHECK(test, mismatches == 0);
}

// ---- Floating point: records and their evaluation ---------------------------------

enum class Operation : u8 { add, sub, mul, div, fma, sqrt, rem, cvt, rint, rintx, cmpq, cmps, toint, fromint };
constexpr u32 operation_count = 14;

constexpr const char* operation_names[operation_count] = {
    "add", "sub", "mul", "div", "fma", "sqrt", "rem", "cvt", "rint", "rintx", "cmpq", "cmps", "toint", "fromint",
};

u32 operand_count(Operation operation) {
    switch (operation) {
    case Operation::fma:
        return 3;
    case Operation::add:
    case Operation::sub:
    case Operation::mul:
    case Operation::div:
    case Operation::rem:
    case Operation::cmpq:
    case Operation::cmps:
        return 2;
    case Operation::sqrt:
    case Operation::cvt:
    case Operation::rint:
    case Operation::rintx:
    case Operation::toint:
    case Operation::fromint:
        return 1;
    }
    trap(Fault::unreachable, MIR_SITE);
}

struct Record {
    Operation operation;
    FloatFormat format;
    Rounding rounding;
    u128 a;
    u128 b;
    u128 c;
    FloatFormat to;
    u32 width;
    Interpret interpret;
    u128 result;
    FloatOrder order;
    u8 flags;
};

struct Outcome {
    u128 bits;
    FloatOrder order;
    u8 flags;
};

bool parse_format(Text token, FloatFormat& format) {
    if (token.count != 1) {
        return false;
    }
    switch (token[0]) {
    case 'h': format = FloatFormat::binary16; return true;
    case 's': format = FloatFormat::binary32; return true;
    case 'd': format = FloatFormat::binary64; return true;
    case 'q': format = FloatFormat::binary128; return true;
    case 'x': format = FloatFormat::x87_extended; return true;
    default: return false;
    }
}

bool parse_mode(Text token, Rounding& rounding) {
    if (token_is(token, "ne")) { rounding = Rounding::nearest_even; return true; }
    if (token_is(token, "tz")) { rounding = Rounding::toward_zero; return true; }
    if (token_is(token, "up")) { rounding = Rounding::upward; return true; }
    if (token_is(token, "dn")) { rounding = Rounding::downward; return true; }
    if (token_is(token, "na")) { rounding = Rounding::nearest_away; return true; }
    return false;
}

bool parse_operation(Text token, Operation& operation) {
    for (u32 i = 0; i < operation_count; i += 1) {
        if (token_is(token, operation_names[i])) {
            operation = static_cast<Operation>(i);
            return true;
        }
    }
    return false;
}

// s16, s32, s64, u32, u64 and so on.
bool parse_integer_type(Text token, u32& width, Interpret& interpret) {
    if (token.count < 2 || (token[0] != 's' && token[0] != 'u')) {
        return false;
    }
    interpret = token[0] == 's' ? Interpret::as_signed : Interpret::as_unsigned;
    Text digits = {token.data + 1, token.count - 1};
    return parse_decimal_small(digits, width) && width >= 1 && width <= 128;
}

bool parse_order(Text token, FloatOrder& order) {
    if (token_is(token, "lt")) { order = FloatOrder::less; return true; }
    if (token_is(token, "eq")) { order = FloatOrder::equal; return true; }
    if (token_is(token, "gt")) { order = FloatOrder::greater; return true; }
    if (token_is(token, "un")) { order = FloatOrder::unordered; return true; }
    return false;
}

bool parse_operand(Text token, bool present, u128& value) {
    if (!present) {
        value = 0;
        return token_is(token, "-");
    }
    return parse_hex(token, value);
}

// "op format mode a b c aux result flags".
bool parse_record(Text line, Record& record) {
    usize position = 0;
    Record parsed = {};
    parsed.to = FloatFormat::binary16;
    parsed.width = 0;
    parsed.interpret = Interpret::as_unsigned;
    parsed.order = FloatOrder::unordered;
    if (!parse_operation(next_token(line, position), parsed.operation)) return false;
    if (!parse_format(next_token(line, position), parsed.format)) return false;
    if (!parse_mode(next_token(line, position), parsed.rounding)) return false;
    u32 operands = operand_count(parsed.operation);
    if (!parse_operand(next_token(line, position), true, parsed.a)) return false;
    if (!parse_operand(next_token(line, position), operands >= 2, parsed.b)) return false;
    if (!parse_operand(next_token(line, position), operands >= 3, parsed.c)) return false;
    Text aux = next_token(line, position);
    if (parsed.operation == Operation::cvt) {
        if (!parse_format(aux, parsed.to)) return false;
    } else if (parsed.operation == Operation::toint || parsed.operation == Operation::fromint) {
        if (!parse_integer_type(aux, parsed.width, parsed.interpret)) return false;
    } else if (!token_is(aux, "-")) {
        return false;
    }
    Text result = next_token(line, position);
    if (parsed.operation == Operation::cmpq || parsed.operation == Operation::cmps) {
        if (!parse_order(result, parsed.order)) return false;
    } else if (!parse_hex(result, parsed.result)) {
        return false;
    }
    u128 flags = 0;
    if (!parse_hex(next_token(line, position), flags) || flags > 0x1F) return false;
    parsed.flags = static_cast<u8>(flags);
    if (next_token(line, position).count != 0) return false;
    record = parsed;
    return true;
}

Float make_float(u128 bits, FloatFormat format) {
    Float value = {bits, format};
    return value;
}

Outcome from_result(FloatResult result) {
    Outcome outcome = {result.value.bits, FloatOrder::unordered, result.flags.bits};
    return outcome;
}

Outcome evaluate(const Record& record, const FloatRules& rules) {
    Float a = make_float(record.a, record.format);
    Float b = make_float(record.b, record.format);
    Float c = make_float(record.c, record.format);
    Rounding rounding = record.rounding;
    switch (record.operation) {
    case Operation::add: return from_result(float_add(a, b, rounding, rules));
    case Operation::sub: return from_result(float_sub(a, b, rounding, rules));
    case Operation::mul: return from_result(float_mul(a, b, rounding, rules));
    case Operation::div: return from_result(float_div(a, b, rounding, rules));
    case Operation::fma: return from_result(float_fma(a, b, c, rounding, rules));
    case Operation::sqrt: return from_result(float_sqrt(a, rounding, rules));
    case Operation::rem: return from_result(float_remainder(a, b, rules));
    case Operation::cvt: return from_result(float_convert(a, record.to, rounding, rules));
    case Operation::rint: return from_result(float_round_to_integral(a, rounding, rules, false));
    case Operation::rintx: return from_result(float_round_to_integral(a, rounding, rules, true));
    case Operation::cmpq:
    case Operation::cmps: {
        FloatComparison comparison = record.operation == Operation::cmpq ? float_compare_quiet(a, b) : float_compare_signaling(a, b);
        Outcome outcome = {0, comparison.order, comparison.flags.bits};
        return outcome;
    }
    case Operation::toint: {
        FloatToFixed converted = float_to_fixed(a, record.width, record.interpret, rounding, rules);
        Outcome outcome = {converted.value.bits, FloatOrder::unordered, converted.flags.bits};
        return outcome;
    }
    case Operation::fromint: {
        FixedInt integer = {record.a & mask_128(record.width), record.width};
        return from_result(fixed_to_float(integer, record.interpret, record.format, rounding, rules));
    }
    }
    trap(Fault::unreachable, MIR_SITE);
}

bool matches(const Record& record, const Outcome& outcome) {
    if (outcome.flags != record.flags) {
        return false;
    }
    if (record.operation == Operation::cmpq || record.operation == Operation::cmps) {
        return outcome.order == record.order;
    }
    return outcome.bits == record.result;
}

// One check per operation, so a failure's site names the operation.
void check_by_operation(Test& test, const u32 (&mismatches)[operation_count]) {
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::add)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::sub)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::mul)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::div)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::fma)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::sqrt)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::rem)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::cvt)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::rint)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::rintx)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::cmpq)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::cmps)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::toint)] == 0);
    MIR_CHECK(test, mismatches[static_cast<u32>(Operation::fromint)] == 0);
}

// ---- Reference (1): the hardware --------------------------------------------------------

void check_oracle_file(Test& test, Bytes path, const FloatRules& rules) {
    DataFile data = {};
    bool loaded = load_data(path, data);
    MIR_CHECK(test, loaded);
    if (!loaded) {
        return;
    }
    Text all = data.mapping.bytes;
    usize position = 0;
    Text line = {nullptr, 0};
    u32 records = 0;
    u32 malformed = 0;
    u32 mismatches[operation_count] = {};
    while (next_line(all, position, line)) {
        usize start = 0;
        Text first = next_token(line, start);
        if (first.count == 0 || first[0] == '#') {
            continue;
        }
        Record record = {};
        if (!parse_record(line, record)) {
            malformed += 1;
            continue;
        }
        records += 1;
        Outcome outcome = evaluate(record, rules);
        if (!matches(record, outcome)) {
            mismatches[static_cast<u32>(record.operation)] += 1;
        }
    }
    release_data(data);
    MIR_CHECK(test, records > 0);
    MIR_CHECK(test, malformed == 0);
    check_by_operation(test, mismatches);
}

void test_float_oracle_x86_64(Test& test) {
    check_oracle_file(test, literal(MIR_TEST_DATA "/float_oracle_x86_64.txt"), float_rules_x86_64);
}

void test_float_oracle_aarch64(Test& test) {
    check_oracle_file(test, literal(MIR_TEST_DATA "/float_oracle_aarch64.txt"), float_rules_aarch64);
}

// ---- Reference (2): Berkeley TestFloat -----------------------------------------------------

// tests/data/testfloat.txt: blocks of testfloat_gen output, each introduced
// by a line "@ <function> <rounding> <tininess>" (function as testfloat_gen
// names it, rounding one of rnear_even rminMag rmin rmax rnear_maxMag,
// tininess before or after), each case "operands... result flags" in
// testfloat_gen's hexadecimal, flags in SoftFloat's bit order. NaN results
// are compared as NaNs (TestFloat's own NaN choice is a build option), and
// an integer result only when `invalid` was not raised.
struct TestFloatBlock {
    bool valid;
    Operation operation;
    FloatFormat format;
    FloatFormat to;
    u32 width;
    Interpret interpret;
    bool integer_source;
    u32 comparison; // 0 eq, 1 le, 2 lt
    Rounding rounding;
    FloatRules rules;
};

bool testfloat_type(Text name, FloatFormat& format, bool& integer, u32& width, Interpret& interpret) {
    integer = false;
    if (token_is(name, "f16")) { format = FloatFormat::binary16; return true; }
    if (token_is(name, "f32")) { format = FloatFormat::binary32; return true; }
    if (token_is(name, "f64")) { format = FloatFormat::binary64; return true; }
    if (token_is(name, "f128")) { format = FloatFormat::binary128; return true; }
    if (token_is(name, "extF80")) { format = FloatFormat::x87_extended; return true; }
    integer = true;
    if (token_is(name, "i32")) { width = 32; interpret = Interpret::as_signed; return true; }
    if (token_is(name, "i64")) { width = 64; interpret = Interpret::as_signed; return true; }
    if (token_is(name, "ui32")) { width = 32; interpret = Interpret::as_unsigned; return true; }
    if (token_is(name, "ui64")) { width = 64; interpret = Interpret::as_unsigned; return true; }
    return false;
}

// Splits `function` at its first underscore.
void split_name(Text function, Text& head, Text& rest) {
    usize i = 0;
    while (i < function.count && function[i] != '_') {
        i += 1;
    }
    Text first = {function.data, i};
    head = first;
    if (i < function.count) {
        Text second = {function.data + i + 1, function.count - i - 1};
        rest = second;
    } else {
        Text none = {function.data + function.count, 0};
        rest = none;
    }
}

TestFloatBlock parse_testfloat_header(Text line) {
    TestFloatBlock block = {};
    block.valid = false;
    usize position = 0;
    next_token(line, position); // "@"
    Text function = next_token(line, position);
    Text rounding = next_token(line, position);
    Text tininess = next_token(line, position);
    if (token_is(rounding, "rnear_even")) block.rounding = Rounding::nearest_even;
    else if (token_is(rounding, "rminMag")) block.rounding = Rounding::toward_zero;
    else if (token_is(rounding, "rmin")) block.rounding = Rounding::downward;
    else if (token_is(rounding, "rmax")) block.rounding = Rounding::upward;
    else if (token_is(rounding, "rnear_maxMag")) block.rounding = Rounding::nearest_away;
    else return block;
    Tininess detect = Tininess::after_rounding;
    if (token_is(tininess, "before")) detect = Tininess::before_rounding;
    else if (!token_is(tininess, "after")) return block;
    FloatRules rules = {detect, NanPropagation::first_nan_operand, NanSign::negative, FmaInfZeroNan::raise_invalid, IntegerOverflow::indefinite};
    block.rules = rules;

    Text head = {nullptr, 0};
    Text rest = {nullptr, 0};
    split_name(function, head, rest);
    bool integer = false;
    if (!testfloat_type(head, block.format, integer, block.width, block.interpret)) return block;
    Text verb = {nullptr, 0};
    Text tail = {nullptr, 0};
    split_name(rest, verb, tail);
    if (integer) {
        // <int>_to_<float>
        bool target_integer = false;
        u32 ignored_width = 0;
        Interpret ignored = Interpret::as_unsigned;
        if (!token_is(verb, "to") || !testfloat_type(tail, block.format, target_integer, ignored_width, ignored) || target_integer) return block;
        block.operation = Operation::fromint;
        block.integer_source = true;
        block.valid = true;
        return block;
    }
    if (token_is(verb, "to")) {
        bool target_integer = false;
        u32 width = 0;
        Interpret interpret = Interpret::as_unsigned;
        FloatFormat to = FloatFormat::binary16;
        if (!testfloat_type(tail, to, target_integer, width, interpret)) return block;
        if (target_integer) {
            block.operation = Operation::toint;
            block.width = width;
            block.interpret = interpret;
        } else {
            block.operation = Operation::cvt;
            block.to = to;
        }
        block.valid = true;
        return block;
    }
    block.valid = true;
    if (token_is(rest, "add")) block.operation = Operation::add;
    else if (token_is(rest, "sub")) block.operation = Operation::sub;
    else if (token_is(rest, "mul")) block.operation = Operation::mul;
    else if (token_is(rest, "div")) block.operation = Operation::div;
    else if (token_is(rest, "rem")) block.operation = Operation::rem;
    else if (token_is(rest, "sqrt")) block.operation = Operation::sqrt;
    else if (token_is(rest, "mulAdd")) block.operation = Operation::fma;
    else if (token_is(rest, "roundToInt")) block.operation = Operation::rintx;
    else if (token_is(rest, "eq")) { block.operation = Operation::cmpq; block.comparison = 0; }
    else if (token_is(rest, "le")) { block.operation = Operation::cmps; block.comparison = 1; }
    else if (token_is(rest, "lt")) { block.operation = Operation::cmps; block.comparison = 2; }
    else if (token_is(rest, "eq_signaling")) { block.operation = Operation::cmps; block.comparison = 0; }
    else if (token_is(rest, "le_quiet")) { block.operation = Operation::cmpq; block.comparison = 1; }
    else if (token_is(rest, "lt_quiet")) { block.operation = Operation::cmpq; block.comparison = 2; }
    else block.valid = false;
    return block;
}

u8 flags_from_softfloat(u128 flags) {
    u8 mapped = 0;
    if ((flags & 0x01) != 0) mapped = mapped | float_inexact;
    if ((flags & 0x02) != 0) mapped = mapped | float_underflow;
    if ((flags & 0x04) != 0) mapped = mapped | float_overflow;
    if ((flags & 0x08) != 0) mapped = mapped | float_divide_by_zero;
    if ((flags & 0x10) != 0) mapped = mapped | float_invalid;
    return mapped;
}

bool is_nan_bits(u128 bits, FloatFormat format) {
    FloatClass kind = float_class(make_float(bits, format));
    return kind == FloatClass::quiet_nan || kind == FloatClass::signaling_nan;
}

// Returns false for a malformed case.
bool check_testfloat_case(const TestFloatBlock& block, Text line, bool& agrees) {
    usize position = 0;
    u32 operands = operand_count(block.operation);
    u128 values[3] = {0, 0, 0};
    for (u32 i = 0; i < operands; i += 1) {
        if (!parse_hex(next_token(line, position), values[i])) return false;
    }
    u128 expected = 0;
    u128 flags = 0;
    if (!parse_hex(next_token(line, position), expected)) return false;
    if (!parse_hex(next_token(line, position), flags)) return false;
    Record record = {};
    record.operation = block.operation;
    record.format = block.format;
    record.rounding = block.rounding;
    record.a = values[0];
    record.b = values[1];
    record.c = values[2];
    record.to = block.to;
    record.width = block.width;
    record.interpret = block.interpret;
    record.flags = flags_from_softfloat(flags);
    Outcome outcome = evaluate(record, block.rules);
    agrees = outcome.flags == record.flags;
    switch (block.operation) {
    case Operation::cmpq:
    case Operation::cmps: {
        bool truth = false;
        if (block.comparison == 0) truth = outcome.order == FloatOrder::equal;
        if (block.comparison == 1) truth = outcome.order == FloatOrder::less || outcome.order == FloatOrder::equal;
        if (block.comparison == 2) truth = outcome.order == FloatOrder::less;
        agrees = agrees && truth == (expected != 0);
        return true;
    }
    case Operation::toint:
        if ((record.flags & float_invalid) == 0) {
            agrees = agrees && outcome.bits == expected;
        }
        return true;
    default: {
        FloatFormat result_format = block.operation == Operation::cvt ? block.to : block.format;
        if (is_nan_bits(expected, result_format)) {
            agrees = agrees && is_nan_bits(outcome.bits, result_format);
        } else {
            agrees = agrees && outcome.bits == expected;
        }
        return true;
    }
    }
}

void test_float_testfloat(Test& test) {
    DataFile data = {};
    bool loaded = load_data(literal(MIR_TEST_DATA "/testfloat.txt"), data);
    MIR_CHECK(test, loaded);
    if (!loaded) {
        return;
    }
    Text all = data.mapping.bytes;
    usize position = 0;
    Text line = {nullptr, 0};
    TestFloatBlock block = {};
    block.valid = false;
    u32 cases = 0;
    u32 malformed = 0;
    u32 mismatches[operation_count] = {};
    while (next_line(all, position, line)) {
        usize start = 0;
        Text first = next_token(line, start);
        if (first.count == 0 || first[0] == '#') {
            continue;
        }
        if (token_is(first, "@")) {
            block = parse_testfloat_header(line);
            if (!block.valid) {
                malformed += 1;
            }
            continue;
        }
        if (!block.valid) {
            malformed += 1;
            continue;
        }
        bool agrees = false;
        if (!check_testfloat_case(block, line, agrees)) {
            malformed += 1;
            continue;
        }
        cases += 1;
        if (!agrees) {
            mismatches[static_cast<u32>(block.operation)] += 1;
        }
    }
    release_data(data);
    MIR_CHECK(test, cases > 0);
    MIR_CHECK(test, malformed == 0);
    check_by_operation(test, mismatches);
}

// ---- Hand-checked vectors -------------------------------------------------------------

void test_float_vectors(Test& test) {
    u32 malformed = 0;
    u32 mismatches[operation_count] = {};
    for (usize i = 0; i < number_vectors.count; i += 1) {
        const NumberVector& vector = number_vectors[i];
        Record record = {};
        if (!parse_record(text_of(vector.record), record)) {
            malformed += 1;
            continue;
        }
        if ((vector.rules & 1) != 0 && !matches(record, evaluate(record, float_rules_x86_64))) {
            mismatches[static_cast<u32>(record.operation)] += 1;
        }
        if ((vector.rules & 2) != 0 && !matches(record, evaluate(record, float_rules_aarch64))) {
            mismatches[static_cast<u32>(record.operation)] += 1;
        }
    }
    MIR_CHECK(test, number_vectors.count > 0);
    MIR_CHECK(test, malformed == 0);
    check_by_operation(test, mismatches);
}

// ---- Generated operands ---------------------------------------------------------------

// The test's own description of the encodings, written from IEEE 754-2019
// table 3.5 and the Intel SDM's x87 format, independent of number_float.cpp.
struct TestFormat {
    FloatFormat format;
    u32 precision;
    u32 width;
    u32 shift;
    u32 top;
    i32 bias;
    bool explicit_integer;
};

constexpr TestFormat test_formats[5] = {
    {FloatFormat::binary16, 11, 16, 10, 0x1F, 15, false},
    {FloatFormat::binary32, 24, 32, 23, 0xFF, 127, false},
    {FloatFormat::binary64, 53, 64, 52, 0x7FF, 1023, false},
    {FloatFormat::binary128, 113, 128, 112, 0x7FFF, 16383, false},
    {FloatFormat::x87_extended, 64, 80, 64, 0x7FFF, 16383, true},
};

const TestFormat& test_format(FloatFormat format) {
    return test_formats[static_cast<u32>(format)];
}

u128 compose(const TestFormat& f, bool negative, u32 biased, u128 fraction) {
    u128 bits = (static_cast<u128>(negative ? 1 : 0) << (f.width - 1)) | (static_cast<u128>(biased) << f.shift);
    bits = bits | (fraction & mask_128(f.precision - 1));
    if (f.explicit_integer && biased != 0) {
        bits = bits | (u128{1} << 63);
    }
    return bits;
}

u128 random_fraction(const TestFormat& f, Generator& generator) {
    return next_wide(generator) & mask_128(f.precision - 1);
}

u32 random_below(Generator& generator, u32 bound) {
    return static_cast<u32>((next_value(generator) >> 32) % bound);
}

// Weighted toward the special cases: signed zeros, the smallest and
// largest subnormals, the smallest normal, the largest finite value,
// infinities, quiet and signaling NaNs with payloads, one and its
// neighbours, the ends of the exponent range, all-ones significands; for
// x87 also invalid encodings and pseudo-denormals.
u128 special_float(const TestFormat& f, Generator& generator) {
    bool negative = (next_value(generator) >> 63) != 0;
    u128 all = mask_128(f.precision - 1);
    u128 quiet = u128{1} << (f.precision - 2);
    u32 kinds = f.explicit_integer ? 18 : 16;
    u32 bias = static_cast<u32>(f.bias);
    switch (random_below(generator, kinds)) {
    case 0: return compose(f, negative, 0, 0);
    case 1: return compose(f, negative, 0, 1);
    case 2: return compose(f, negative, 0, all);
    case 3: return compose(f, negative, 1, 0);
    case 4: return compose(f, negative, f.top - 1, all);
    case 5: return compose(f, negative, f.top, 0);
    case 6: return compose(f, negative, f.top, quiet | (random_fraction(f, generator) & (quiet - 1)));
    case 7: {
        u128 payload = random_fraction(f, generator) & (quiet - 1);
        return compose(f, negative, f.top, payload == 0 ? 1 : payload);
    }
    case 8: return compose(f, negative, bias, 0);
    case 9: return compose(f, negative, bias - random_below(generator, 2), random_below(generator, 2) != 0 ? 1 : all);
    case 10: return compose(f, negative, 0, random_fraction(f, generator));
    case 11: return compose(f, negative, 1 + random_below(generator, f.top - 1), random_fraction(f, generator));
    case 12: return compose(f, negative, 1 + random_below(generator, 3), random_fraction(f, generator));
    case 13: return compose(f, negative, f.top - 1 - random_below(generator, 3), random_fraction(f, generator));
    case 14: return compose(f, negative, 1 + random_below(generator, f.top - 1), all);
    case 15: return compose(f, negative, bias - 4 + random_below(generator, 9), random_fraction(f, generator));
    case 16: {
        u128 sign = static_cast<u128>(negative ? 1 : 0) << 79;
        u128 exponent = static_cast<u128>(1 + random_below(generator, f.top - 1)) << 64;
        return sign | exponent | (random_fraction(f, generator) & all);
    }
    default:
        return (static_cast<u128>(negative ? 1 : 0) << 79) | (u128{1} << 63) | (random_fraction(f, generator) & all);
    }
}

u32 biased_of(const TestFormat& f, u128 bits) {
    return static_cast<u32>(bits >> f.shift) & f.top;
}

// Independent, or of a's exponent less 0, 1, p - 1, p, p + 1 or p + 2.
u128 second_float(const TestFormat& f, u128 a, Generator& generator) {
    if (random_below(generator, 2) == 0) {
        return special_float(f, generator);
    }
    i64 offsets[6] = {0, 1, f.precision - 1, f.precision, f.precision + 1, f.precision + 2};
    i64 biased = static_cast<i64>(biased_of(f, a)) - offsets[random_below(generator, 6)];
    if (biased_of(f, a) == f.top || biased >= static_cast<i64>(f.top)) {
        return special_float(f, generator);
    }
    bool negative = random_below(generator, 2) != 0;
    if (biased < 1) {
        return compose(f, negative, 0, random_fraction(f, generator));
    }
    return compose(f, negative, static_cast<u32>(biased), random_fraction(f, generator));
}

bool is_nan_class(FloatClass kind) {
    return kind == FloatClass::quiet_nan || kind == FloatClass::signaling_nan;
}

bool is_number_class(FloatClass kind) {
    return !is_nan_class(kind) && kind != FloatClass::invalid_encoding;
}

bool is_finite_nonzero_class(FloatClass kind) {
    return kind == FloatClass::negative_normal || kind == FloatClass::negative_subnormal ||
           kind == FloatClass::positive_normal || kind == FloatClass::positive_subnormal;
}

bool same_result(FloatResult x, FloatResult y) {
    return x.value.bits == y.value.bits && x.value.format == y.value.format && x.flags.bits == y.flags.bits;
}

FloatOrder mirror(FloatOrder order) {
    if (order == FloatOrder::less) return FloatOrder::greater;
    if (order == FloatOrder::greater) return FloatOrder::less;
    return order;
}

constexpr Rounding all_roundings[5] = {Rounding::nearest_even, Rounding::toward_zero, Rounding::upward, Rounding::downward, Rounding::nearest_away};

// ---- Reference (3): exact identities ------------------------------------------------------

struct IdentityCounts {
    u32 commutative;
    u32 multiply_by_one;
    u32 subtract_as_add;
    u32 fma_with_zero;
    u32 comparison;
    u32 round_trip;
    u32 exact_square;
};

void check_identities(const TestFormat& f, const FloatRules& rules, Rounding rounding, Generator& generator, IdentityCounts& failures) {
    FloatFormat format = f.format;
    Float one = make_float(compose(f, false, static_cast<u32>(f.bias), 0), format);
    Float positive_zero = make_float(0, format);
    for (u32 round = 0; round < 1500; round += 1) {
        Float a = make_float(special_float(f, generator), format);
        Float b = make_float(second_float(f, a.bits, generator), format);
        FloatClass class_a = float_class(a);
        FloatClass class_b = float_class(b);

        FloatResult ab = float_add(a, b, rounding, rules);
        FloatResult ba = float_add(b, a, rounding, rules);
        if (!is_nan_class(float_class(ab.value)) && !same_result(ab, ba)) failures.commutative += 1;
        FloatResult mab = float_mul(a, b, rounding, rules);
        FloatResult mba = float_mul(b, a, rounding, rules);
        if (!is_nan_class(float_class(mab.value)) && !same_result(mab, mba)) failures.commutative += 1;

        if (is_number_class(class_a)) {
            FloatResult product = float_mul(a, one, rounding, rules);
            if (product.value.bits != a.bits || product.flags.bits != 0) failures.multiply_by_one += 1;
        }

        if (!is_nan_class(class_b)) {
            Float negated = make_float(b.bits ^ (u128{1} << (f.width - 1)), format);
            if (!same_result(float_sub(a, b, rounding, rules), float_add(a, negated, rounding, rules))) failures.subtract_as_add += 1;
        }

        if (is_finite_nonzero_class(class_a) && is_finite_nonzero_class(class_b)) {
            if (!same_result(float_fma(a, b, positive_zero, rounding, rules), mab)) failures.fma_with_zero += 1;
        }

        FloatComparison quiet_ab = float_compare_quiet(a, b);
        FloatComparison quiet_ba = float_compare_quiet(b, a);
        FloatComparison signaling_ab = float_compare_signaling(a, b);
        FloatComparison signaling_ba = float_compare_signaling(b, a);
        bool comparisons = quiet_ab.order == mirror(quiet_ba.order) && quiet_ab.flags.bits == quiet_ba.flags.bits;
        comparisons = comparisons && signaling_ab.order == quiet_ab.order && signaling_ab.flags.bits == signaling_ba.flags.bits;
        if (is_number_class(class_a)) {
            FloatComparison self = float_compare_signaling(a, a);
            comparisons = comparisons && self.order == FloatOrder::equal && self.flags.bits == 0;
        } else {
            comparisons = comparisons && quiet_ab.order == FloatOrder::unordered && signaling_ab.flags.bits == float_invalid;
        }
        if (!comparisons) failures.comparison += 1;

        // Widening is exact and narrowing back restores the bits.
        if (is_number_class(class_a)) {
            for (u32 w = 0; w < 5; w += 1) {
                const TestFormat& wide = test_formats[w];
                bool wider = wide.precision > f.precision && wide.bias >= f.bias;
                if (!wider) continue;
                FloatResult widened = float_convert(a, wide.format, rounding, rules);
                FloatResult back = float_convert(widened.value, format, rounding, rules);
                if (widened.flags.bits != 0 || back.flags.bits != 0 || back.value.bits != a.bits) failures.round_trip += 1;
            }
        }
    }
    // sqrt of exact squares: y = m * 2^k with m below 2^(p/2), x = y * y exact.
    u32 half = f.precision / 2;
    i32 spread = f.bias / 4;
    for (u32 round = 0; round < 300; round += 1) {
        u64 m = 1 + (next_value(generator) >> (64 - half));
        if (m >= (u64{1} << half)) m = (u64{1} << half) - 1;
        i32 k = static_cast<i32>(random_below(generator, static_cast<u32>(2 * spread + 1))) - spread;
        FixedInt integer = {m, 64};
        FloatResult base = fixed_to_float(integer, Interpret::as_unsigned, format, rounding, rules);
        Float scale = make_float(compose(f, false, static_cast<u32>(f.bias + k), 0), format);
        FloatResult y = float_mul(base.value, scale, rounding, rules);
        FloatResult x = float_mul(y.value, y.value, rounding, rules);
        FloatResult root = float_sqrt(x.value, rounding, rules);
        bool exact = base.flags.bits == 0 && y.flags.bits == 0 && x.flags.bits == 0;
        if (!exact || root.value.bits != y.value.bits || root.flags.bits != 0) failures.exact_square += 1;
    }
}

void test_float_identities(Test& test) {
    Generator generator = {0x0B01'0008'0000'0004};
    IdentityCounts failures = {};
    const FloatRules* rule_sets[2] = {&float_rules_x86_64, &float_rules_aarch64};
    for (u32 f = 0; f < 5; f += 1) {
        for (u32 r = 0; r < 2; r += 1) {
            for (u32 m = 0; m < 5; m += 1) {
                check_identities(test_formats[f], *rule_sets[r], all_roundings[m], generator, failures);
            }
        }
    }
    MIR_CHECK(test, failures.commutative == 0);
    MIR_CHECK(test, failures.multiply_by_one == 0);
    MIR_CHECK(test, failures.subtract_as_add == 0);
    MIR_CHECK(test, failures.fma_with_zero == 0);
    MIR_CHECK(test, failures.comparison == 0);
    MIR_CHECK(test, failures.round_trip == 0);
    MIR_CHECK(test, failures.exact_square == 0);
}

// Figueroa ("When is double rounding innocuous?", SIGNUM Newsletter 30(3),
// 1995): for +, -, *, / and sqrt of p-bit operands, rounding the exact
// result to q >= 2p + 2 bits and then to p bits equals rounding it to p bits
// once, to nearest. With the same directed mode, two roundings onto nested
// grids always equal one. So binary16 against binary64 (53 >= 24),
// binary32 against binary64 (53 >= 50) and binary64 against binary128
// (113 >= 108) must agree bit for bit, with the same invalid, divide by
// zero, overflow and inexact flags (underflow may differ: tininess is
// judged on different values).
struct FormatPair {
    FloatFormat narrow;
    FloatFormat wide;
};

void test_float_double_rounding(Test& test) {
    constexpr FormatPair pairs[3] = {
        {FloatFormat::binary16, FloatFormat::binary64},
        {FloatFormat::binary32, FloatFormat::binary64},
        {FloatFormat::binary64, FloatFormat::binary128},
    };
    constexpr Rounding modes[4] = {Rounding::nearest_even, Rounding::toward_zero, Rounding::upward, Rounding::downward};
    const FloatRules& rules = float_rules_x86_64;
    Generator generator = {0x0B01'0008'0000'0005};
    u32 mismatches[5] = {};
    u8 compared = float_invalid | float_divide_by_zero | float_overflow | float_inexact;
    for (u32 p = 0; p < 3; p += 1) {
        const TestFormat& f = test_format(pairs[p].narrow);
        for (u32 m = 0; m < 4; m += 1) {
            Rounding rounding = modes[m];
            for (u32 round = 0; round < 6000; round += 1) {
                Float a = make_float(special_float(f, generator), f.format);
                Float b = make_float(second_float(f, a.bits, generator), f.format);
                Float wa = float_convert(a, pairs[p].wide, rounding, rules).value;
                Float wb = float_convert(b, pairs[p].wide, rounding, rules).value;
                FloatResult direct[5] = {
                    float_add(a, b, rounding, rules), float_sub(a, b, rounding, rules), float_mul(a, b, rounding, rules),
                    float_div(a, b, rounding, rules), float_sqrt(a, rounding, rules),
                };
                FloatResult wide[5] = {
                    float_add(wa, wb, rounding, rules), float_sub(wa, wb, rounding, rules), float_mul(wa, wb, rounding, rules),
                    float_div(wa, wb, rounding, rules), float_sqrt(wa, rounding, rules),
                };
                for (u32 o = 0; o < 5; o += 1) {
                    if (is_nan_class(float_class(direct[o].value))) continue;
                    FloatResult narrowed = float_convert(wide[o].value, f.format, rounding, rules);
                    u8 expected_flags = static_cast<u8>((wide[o].flags.bits | narrowed.flags.bits) & compared);
                    bool agrees = narrowed.value.bits == direct[o].value.bits && (direct[o].flags.bits & compared) == expected_flags;
                    if (!agrees) mismatches[o] += 1;
                }
            }
        }
    }
    MIR_CHECK(test, mismatches[0] == 0);
    MIR_CHECK(test, mismatches[1] == 0);
    MIR_CHECK(test, mismatches[2] == 0);
    MIR_CHECK(test, mismatches[3] == 0);
    MIR_CHECK(test, mismatches[4] == 0);
}

// ---- Square root verified in integers ------------------------------------------------------

// x = X * 2^ex for a positive finite binary16 or binary32 encoding.
struct Scaled {
    u64 integer;
    i32 exponent;
};

Scaled scaled_of(const TestFormat& f, u128 bits) {
    u32 biased = biased_of(f, bits);
    u64 fraction = static_cast<u64>(bits & mask_128(f.precision - 1));
    Scaled scaled = {fraction, 1 - f.bias - static_cast<i32>(f.precision - 1)};
    if (biased != 0) {
        scaled.integer = fraction | (u64{1} << (f.precision - 1));
        scaled.exponent = static_cast<i32>(biased) - f.bias - static_cast<i32>(f.precision - 1);
    }
    return scaled;
}

// The power of two between the scales of the squares (quarter units of r's
// last place) and of x.
i32 square_gap(i32 er, Scaled x) {
    i32 gap = x.exponent - 2 * (er - 2);
    return gap;
}

// Sign of K^2 * 2^(2 * (er - 2)) - X * 2^ex, K below 2^28, the exponent gap
// established by the caller to lie in 0..80.
i32 compare_square(u64 k, i32 er, Scaled x) {
    i32 gap = square_gap(er, x);
    u128 square = static_cast<u128>(k) * k;
    require(gap >= 0 && gap <= 80, MIR_SITE);
    u128 target = static_cast<u128>(x.integer) << gap;
    if (square < target) return -1;
    if (square > target) return 1;
    return 0;
}

// Whether r is sqrt(x) correctly rounded under the mode, with the right
// inexact flag, by comparing squares of r and of its neighbours and
// midpoints (as multiples of a quarter of r's unit in the last place) with
// x in exact integers. No root of a p-bit value is a midpoint, so the
// nearest modes share one condition.
bool verify_root(const TestFormat& f, u128 x_bits, FloatResult root, Rounding rounding) {
    Scaled x = scaled_of(f, x_bits);
    Scaled r = scaled_of(f, root.value.bits);
    u32 r_biased = biased_of(f, root.value.bits);
    if (r_biased == 0 || r_biased == f.top) return false; // roots of finite positive values are normal
    u64 R = r.integer;
    i32 er = r.exponent;
    // A root this far from sqrt(x) is wrong; the comparisons below need the
    // gap in range.
    i32 gap = square_gap(er, x);
    if (gap < 0 || gap > 80) return false;
    bool power_of_two = R == (u64{1} << (f.precision - 1)) && r_biased > 1;
    u64 below = power_of_two ? 2 : 4;   // the lower neighbour, in quarter units: 4R - below
    i32 at_r = compare_square(4 * R, er, x);
    bool inexact = at_r != 0;
    if (inexact != ((root.flags.bits & float_inexact) != 0)) return false;
    if ((root.flags.bits & ~float_inexact) != 0) return false;
    switch (rounding) {
    case Rounding::toward_zero:
    case Rounding::downward:
        return at_r <= 0 && compare_square(4 * R + 4, er, x) > 0;
    case Rounding::upward:
        return at_r >= 0 && compare_square(4 * R - below, er, x) < 0;
    case Rounding::nearest_even:
    case Rounding::nearest_away:
        return compare_square(4 * R - below / 2, er, x) < 0 && compare_square(4 * R + 2, er, x) > 0;
    }
    return false;
}

void test_float_sqrt_verified(Test& test) {
    u32 mismatches = 0;
    u32 special_mismatches = 0;
    const TestFormat& h = test_format(FloatFormat::binary16);
    for (u32 bits = 0; bits < 0x10000; bits += 1) {
        Float a = make_float(bits, FloatFormat::binary16);
        FloatClass kind = float_class(a);
        for (u32 m = 0; m < 5; m += 1) {
            FloatResult root = float_sqrt(a, all_roundings[m], float_rules_x86_64);
            if (kind == FloatClass::positive_normal || kind == FloatClass::positive_subnormal) {
                if (!verify_root(h, bits, root, all_roundings[m])) mismatches += 1;
            } else if (kind == FloatClass::positive_zero || kind == FloatClass::negative_zero || kind == FloatClass::positive_infinity) {
                if (root.value.bits != bits || root.flags.bits != 0) special_mismatches += 1;
            } else if (kind == FloatClass::quiet_nan) {
                if (root.value.bits != bits || root.flags.bits != 0) special_mismatches += 1;
            } else if (kind == FloatClass::signaling_nan) {
                if (root.value.bits != (bits | 0x0200) || root.flags.bits != float_invalid) special_mismatches += 1;
            } else {
                if (root.value.bits != 0xFE00 || root.flags.bits != float_invalid) special_mismatches += 1;
            }
        }
    }
    const TestFormat& s = test_format(FloatFormat::binary32);
    Generator generator = {0x0B01'0008'0000'0006};
    for (u32 round = 0; round < 200000; round += 1) {
        u32 bits = static_cast<u32>(next_value(generator) >> 33); // positive
        if (round < 256) bits = round; // the smallest subnormals
        Float a = make_float(bits, FloatFormat::binary32);
        FloatClass kind = float_class(a);
        if (kind != FloatClass::positive_normal && kind != FloatClass::positive_subnormal) continue;
        Rounding rounding = all_roundings[round % 5];
        FloatResult root = float_sqrt(a, rounding, float_rules_aarch64);
        if (!verify_root(s, bits, root, rounding)) mismatches += 1;
    }
    MIR_CHECK(test, mismatches == 0);
    MIR_CHECK(test, special_mismatches == 0);
}

// ---- Classification, default NaNs, rules ----------------------------------------------------

void test_float_class_and_defaults(Test& test) {
    // binary64 boundaries.
    MIR_CHECK(test, float_class(make_float(0, FloatFormat::binary64)) == FloatClass::positive_zero);
    MIR_CHECK(test, float_class(make_float(u128{1} << 63, FloatFormat::binary64)) == FloatClass::negative_zero);
    MIR_CHECK(test, float_class(make_float(1, FloatFormat::binary64)) == FloatClass::positive_subnormal);
    MIR_CHECK(test, float_class(make_float(0x0010000000000000, FloatFormat::binary64)) == FloatClass::positive_normal);
    MIR_CHECK(test, float_class(make_float(0xFFF0000000000000, FloatFormat::binary64)) == FloatClass::negative_infinity);
    MIR_CHECK(test, float_class(make_float(0x7FF8000000000000, FloatFormat::binary64)) == FloatClass::quiet_nan);
    MIR_CHECK(test, float_class(make_float(0x7FF0000000000001, FloatFormat::binary64)) == FloatClass::signaling_nan);
    // x87: Intel SDM vol. 1, table 8-3.
    constexpr u128 x87_exponent = u128{0x7FFF} << 64;
    constexpr u128 integer_bit = u128{1} << 63;
    MIR_CHECK(test, float_class(make_float(x87_exponent | integer_bit, FloatFormat::x87_extended)) == FloatClass::positive_infinity);
    MIR_CHECK(test, float_class(make_float(x87_exponent, FloatFormat::x87_extended)) == FloatClass::invalid_encoding);
    MIR_CHECK(test, float_class(make_float(x87_exponent | 1, FloatFormat::x87_extended)) == FloatClass::invalid_encoding);
    MIR_CHECK(test, float_class(make_float(x87_exponent | integer_bit | 1, FloatFormat::x87_extended)) == FloatClass::signaling_nan);
    MIR_CHECK(test, float_class(make_float(integer_bit, FloatFormat::x87_extended)) == FloatClass::invalid_encoding);
    MIR_CHECK(test, float_class(make_float(1, FloatFormat::x87_extended)) == FloatClass::positive_subnormal);
    MIR_CHECK(test, float_class(make_float((u128{0x3FFF} << 64) | 1, FloatFormat::x87_extended)) == FloatClass::invalid_encoding);
    MIR_CHECK(test, float_class(make_float((u128{0x3FFF} << 64) | integer_bit, FloatFormat::x87_extended)) == FloatClass::positive_normal);
    // Default NaNs.
    MIR_CHECK(test, float_default_nan(FloatFormat::binary32, float_rules_x86_64).bits == 0xFFC00000);
    MIR_CHECK(test, float_default_nan(FloatFormat::binary32, float_rules_aarch64).bits == 0x7FC00000);
    MIR_CHECK(test, float_default_nan(FloatFormat::binary16, float_rules_aarch64).bits == 0x7E00);
    MIR_CHECK(test, float_default_nan(FloatFormat::binary64, float_rules_x86_64).bits == 0xFFF8000000000000);
    MIR_CHECK(test, float_default_nan(FloatFormat::binary128, float_rules_aarch64).bits == (u128{0x7FFF8} << 108));
    MIR_CHECK(test, float_default_nan(FloatFormat::x87_extended, float_rules_x86_64).bits == ((u128{0xFFFF} << 64) | (u128{0xC} << 60)));
    // The rules records as declared.
    MIR_CHECK(test, float_rules_x86_64.tininess == Tininess::after_rounding && float_rules_x86_64.propagation == NanPropagation::first_nan_operand);
    MIR_CHECK(test, float_rules_x86_64.default_nan_sign == NanSign::negative && float_rules_x86_64.integer_overflow == IntegerOverflow::indefinite);
    MIR_CHECK(test, float_rules_aarch64.tininess == Tininess::before_rounding && float_rules_aarch64.propagation == NanPropagation::signaling_first);
    MIR_CHECK(test, float_rules_aarch64.default_nan_sign == NanSign::positive && float_rules_aarch64.integer_overflow == IntegerOverflow::saturate);
}

// Every binary16 value converted to the integer widths at and around every
// boundary of 1..128 under every mode, checked against the rounding of the
// exact value written here: for binary16 the exact value is an integer
// multiple of 2^-24, so the test rounds X * 2^ex directly.
void test_float_to_fixed_binary16(Test& test) {
    constexpr u32 widths[16] = {1, 2, 3, 7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128};
    const TestFormat& h = test_format(FloatFormat::binary16);
    u32 mismatches = 0;
    for (u32 bits = 0; bits < 0x10000; bits += 1) {
        Float a = make_float(bits, FloatFormat::binary16);
        FloatClass kind = float_class(a);
        bool negative = (bits >> 15) != 0;
        bool number = kind != FloatClass::quiet_nan && kind != FloatClass::signaling_nan &&
                      kind != FloatClass::positive_infinity && kind != FloatClass::negative_infinity;
        Scaled x = scaled_of(h, bits);
        for (u32 m = 0; m < 5; m += 1) {
            Rounding rounding = all_roundings[m];
            // The exact integer rounding of X * 2^ex: magnitude < 2^16 always.
            u64 magnitude = 0;
            bool inexact = false;
            if (number) {
                if (x.exponent >= 0) {
                    magnitude = x.integer << x.exponent;
                } else {
                    u32 drop = static_cast<u32>(-x.exponent);
                    u64 kept = drop >= 64 ? 0 : x.integer >> drop;
                    u64 rest = drop >= 64 ? x.integer : x.integer - (kept << drop);
                    u64 half = drop >= 64 ? 0 : u64{1} << (drop - 1);
                    bool above_half = drop >= 64 ? false : rest > half;
                    bool at_half = drop >= 64 ? false : rest == half;
                    inexact = rest != 0;
                    bool up = false;
                    if (rounding == Rounding::nearest_even) up = above_half || (at_half && (kept & 1) != 0);
                    if (rounding == Rounding::nearest_away) up = above_half || at_half;
                    if (rounding == Rounding::upward) up = !negative && inexact;
                    if (rounding == Rounding::downward) up = negative && inexact;
                    magnitude = kept + (up ? 1 : 0);
                }
            }
            for (u32 w = 0; w < 16; w += 1) {
                u32 width = widths[w];
                for (u32 s = 0; s < 2; s += 1) {
                    Interpret interpret = s == 0 ? Interpret::as_unsigned : Interpret::as_signed;
                    FloatToFixed x86 = float_to_fixed(a, width, interpret, rounding, float_rules_x86_64);
                    FloatToFixed arm = float_to_fixed(a, width, interpret, rounding, float_rules_aarch64);
                    u128 mask = mask_128(width);
                    bool in_range = number;
                    if (number) {
                        if (interpret == Interpret::as_unsigned) {
                            in_range = negative ? magnitude == 0 : (width >= 64 || magnitude <= (u64{1} << width) - 1);
                        } else {
                            u128 limit = u128{1} << (width - 1);
                            in_range = negative ? magnitude <= limit : magnitude < limit;
                        }
                    }
                    bool agrees = x86.value.width == width && arm.value.width == width;
                    if (in_range) {
                        u128 value = negative ? (u128{0} - magnitude) & mask : magnitude;
                        u8 flags = inexact ? float_inexact : 0;
                        agrees = agrees && x86.value.bits == value && arm.value.bits == value;
                        agrees = agrees && x86.flags.bits == flags && arm.flags.bits == flags;
                    } else {
                        bool nan = kind == FloatClass::quiet_nan || kind == FloatClass::signaling_nan;
                        u128 indefinite = interpret == Interpret::as_signed ? u128{1} << (width - 1) : mask;
                        u128 saturated = 0;
                        if (!nan) {
                            if (interpret == Interpret::as_signed) saturated = negative ? u128{1} << (width - 1) : mask >> 1;
                            else saturated = negative ? 0 : mask;
                        }
                        agrees = agrees && x86.value.bits == indefinite && arm.value.bits == saturated;
                        agrees = agrees && x86.flags.bits == float_invalid && arm.flags.bits == float_invalid;
                    }
                    if (!agrees) mismatches += 1;
                }
            }
        }
    }
    MIR_CHECK(test, mismatches == 0);
}

const TestCase number_cases[] = {
    {"number_fixed_small_widths", test_fixed_small_widths},
    {"number_fixed_bounds", test_fixed_bounds},
    {"number_fixed_wide_widths", test_fixed_wide_widths},
    {"number_divide_u128", test_divide_u128},
    {"number_float_oracle_x86_64", test_float_oracle_x86_64},
    {"number_float_oracle_aarch64", test_float_oracle_aarch64},
    {"number_float_testfloat", test_float_testfloat},
    {"number_float_vectors", test_float_vectors},
    {"number_float_identities", test_float_identities},
    {"number_float_double_rounding", test_float_double_rounding},
    {"number_float_sqrt_verified", test_float_sqrt_verified},
    {"number_float_class_and_defaults", test_float_class_and_defaults},
    {"number_float_to_fixed_binary16", test_float_to_fixed_binary16},
};

} // namespace

extern const Span<const TestCase> number_tests = {number_cases, sizeof(number_cases) / sizeof(number_cases[0])};

} // namespace mir::core
