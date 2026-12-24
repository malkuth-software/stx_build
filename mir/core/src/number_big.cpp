// MIR.Core module 8, `number`: unbounded integers over caller-supplied limb
// storage. See number.hpp for every contract.
//
// A BigInt is a sign and a canonical little-endian magnitude of u64 limbs,
// viewed in storage the caller owns. Every operation checks the capacity it
// states before writing, writes its result into the storage it is given and
// never writes an operand, so operands may alias each other. Products and
// quotient digits use u128; the one 128-by-128 division is divide_u128.

#include "mir/core/number.hpp"

namespace mir::core {

namespace {

constexpr u128 limb_base = u128{1} << 64;

void require_canonical(BigInt a) {
    if (a.count == 0) {
        require(!a.negative, MIR_SITE);
        return;
    }
    require(a.limbs != nullptr && a.limbs[a.count - 1] != 0, MIR_SITE);
}

u32 trimmed_count(const u64* limbs, u32 count) {
    u32 n = count;
    while (n > 0 && limbs[n - 1] == 0) {
        n -= 1;
    }
    return n;
}

// The canonical value over limbs[0..count), which the caller wrote.
BigInt make_big(const u64* limbs, u32 count, bool negative) {
    u32 n = trimmed_count(limbs, count);
    if (n == 0) {
        return big_zero();
    }
    BigInt value = {limbs, n, negative};
    return value;
}

Result<BigInt> refused() {
    return failure(Status::limit, big_zero());
}

// The result over storage, `limit` above big_limb_limit (nothing else was
// written but the storage, which the caller gave for writing).
Result<BigInt> finished(const u64* limbs, u32 count, bool negative) {
    BigInt value = make_big(limbs, count, negative);
    if (value.count > big_limb_limit) {
        return refused();
    }
    return success(value);
}

bool has_capacity(Span<u64> storage, u64 needed) {
    return static_cast<u64>(storage.count) >= needed;
}

i32 compare_limbs(const u64* a, u32 a_count, const u64* b, u32 b_count) {
    if (a_count != b_count) {
        return a_count < b_count ? -1 : 1;
    }
    u32 i = a_count;
    while (i > 0) {
        i -= 1;
        if (a[i] != b[i]) {
            return a[i] < b[i] ? -1 : 1;
        }
    }
    return 0;
}

void copy_limbs(u64* to, const u64* from, u32 count) {
    for (u32 i = 0; i < count; i += 1) {
        to[i] = from[i];
    }
}

// r[0..a_count] = a + b with a_count >= b_count; r has a_count + 1 limbs.
void add_limbs(u64* r, const u64* a, u32 a_count, const u64* b, u32 b_count) {
    u64 carry = 0;
    for (u32 i = 0; i < a_count; i += 1) {
        u128 sum = static_cast<u128>(a[i]) + carry;
        if (i < b_count) {
            sum += b[i];
        }
        r[i] = static_cast<u64>(sum);
        carry = static_cast<u64>(sum >> 64);
    }
    r[a_count] = carry;
}

// r[0..a_count) = a - b with a >= b in magnitude.
void sub_limbs(u64* r, const u64* a, u32 a_count, const u64* b, u32 b_count) {
    u64 borrow = 0;
    for (u32 i = 0; i < a_count; i += 1) {
        u64 subtrahend = i < b_count ? b[i] : 0;
        u64 difference = a[i] - subtrahend - borrow;
        bool next_borrow = a[i] < subtrahend || (a[i] - subtrahend) < borrow;
        r[i] = difference;
        borrow = next_borrow ? 1 : 0;
    }
}

// Sign-magnitude addition of a and of b's magnitude with sign b_negative.
Result<BigInt> add_signed(BigInt a, BigInt b, bool b_negative, Span<u64> storage) {
    require_canonical(a);
    require_canonical(b);
    u32 longest = maximum(a.count, b.count);
    if (!has_capacity(storage, static_cast<u64>(longest) + 1)) {
        return refused();
    }
    u64* r = storage.data;
    if (b.count == 0) {
        copy_limbs(r, a.limbs, a.count);
        return finished(r, a.count, a.negative);
    }
    if (a.count == 0) {
        copy_limbs(r, b.limbs, b.count);
        return finished(r, b.count, b_negative);
    }
    if (a.negative == b_negative) {
        bool a_longer = a.count >= b.count;
        const u64* longer = a_longer ? a.limbs : b.limbs;
        u32 longer_count = a_longer ? a.count : b.count;
        const u64* shorter = a_longer ? b.limbs : a.limbs;
        u32 shorter_count = a_longer ? b.count : a.count;
        add_limbs(r, longer, longer_count, shorter, shorter_count);
        return finished(r, longer_count + 1, a.negative);
    }
    i32 order = compare_limbs(a.limbs, a.count, b.limbs, b.count);
    if (order == 0) {
        return success(big_zero());
    }
    bool a_larger = order > 0;
    const u64* larger = a_larger ? a.limbs : b.limbs;
    u32 larger_count = a_larger ? a.count : b.count;
    const u64* smaller = a_larger ? b.limbs : a.limbs;
    u32 smaller_count = a_larger ? b.count : a.count;
    sub_limbs(r, larger, larger_count, smaller, smaller_count);
    return finished(r, larger_count, a_larger ? a.negative : b_negative);
}

// q[0..count) = a / divisor, returning the remainder; divisor nonzero. q
// may be a.
u64 divide_by_limb(u64* q, const u64* a, u32 count, u64 divisor) {
    u64 remainder = 0;
    u32 i = count;
    while (i > 0) {
        i -= 1;
        u128 numerator = (static_cast<u128>(remainder) << 64) | a[i];
        U128Division step = divide_u128(numerator, divisor);
        q[i] = static_cast<u64>(step.quotient);
        remainder = static_cast<u64>(step.remainder);
    }
    return remainder;
}

// r[0..count + 1) = a << shift, 0 <= shift < 64.
void shift_left_limbs(u64* r, const u64* a, u32 count, u32 shift) {
    if (shift == 0) {
        copy_limbs(r, a, count);
        r[count] = 0;
        return;
    }
    u64 carry = 0;
    for (u32 i = 0; i < count; i += 1) {
        r[i] = (a[i] << shift) | carry;
        carry = a[i] >> (64 - shift);
    }
    r[count] = carry;
}

constexpr u64 ten_to_19 = 10000000000000000000ull;

u64 power_of_ten(u32 digits) {
    u64 power = 1;
    for (u32 i = 0; i < digits; i += 1) {
        power *= 10;
    }
    return power;
}

bool is_digit(u8 c) {
    return c >= '0' && c <= '9';
}

u32 decimal_length(u64 value) {
    u32 length = 1;
    u64 rest = value;
    while (rest >= 10) {
        rest = rest / 10;
        length += 1;
    }
    return length;
}

// The decimal digits of value in exactly `width` bytes at `at`, zero-padded.
void write_digits(u8* at, u64 value, u32 width) {
    u64 rest = value;
    u32 i = width;
    while (i > 0) {
        i -= 1;
        at[i] = static_cast<u8>('0' + rest % 10);
        rest = rest / 10;
    }
}

} // namespace

// ---- Construction ----------------------------------------------------------------

BigInt big_zero() {
    BigInt zero = {nullptr, 0, false};
    return zero;
}

Result<BigInt> big_from_u64(u64 value, Span<u64> storage) {
    if (value == 0) {
        return success(big_zero());
    }
    if (!has_capacity(storage, 1)) {
        return refused();
    }
    storage.data[0] = value;
    return success(make_big(storage.data, 1, false));
}

Result<BigInt> big_from_i64(i64 value, Span<u64> storage) {
    if (value == 0) {
        return success(big_zero());
    }
    if (!has_capacity(storage, 1)) {
        return refused();
    }
    u64 magnitude = static_cast<u64>(value);
    if (value < 0) {
        magnitude = u64{0} - magnitude;
    }
    storage.data[0] = magnitude;
    return success(make_big(storage.data, 1, value < 0));
}

Result<BigInt> big_from_fixed(FixedInt value, Interpret interpret, Span<u64> storage) {
    FixedInt checked = fixed_truncate(value, value.width);
    bool negative = interpret == Interpret::as_signed && ((checked.bits >> (checked.width - 1)) & 1) != 0;
    u128 magnitude = checked.bits;
    if (negative) {
        u128 mask = checked.width == 128 ? ~u128{0} : (u128{1} << checked.width) - 1;
        magnitude = (u128{0} - checked.bits) & mask;
    }
    if (magnitude == 0) {
        return success(big_zero());
    }
    if (!has_capacity(storage, 2)) {
        return refused();
    }
    storage.data[0] = static_cast<u64>(magnitude);
    storage.data[1] = static_cast<u64>(magnitude >> 64);
    return success(make_big(storage.data, 2, negative));
}

// ---- Arithmetic --------------------------------------------------------------------

Result<BigInt> big_add(BigInt a, BigInt b, Span<u64> storage) {
    return add_signed(a, b, b.negative, storage);
}

Result<BigInt> big_sub(BigInt a, BigInt b, Span<u64> storage) {
    return add_signed(a, b, b.count != 0 && !b.negative, storage);
}

// The product has a.count + b.count - 1 or a.count + b.count limbs, so the
// bound is checked before any work.
Result<BigInt> big_mul(BigInt a, BigInt b, Span<u64> storage) {
    require_canonical(a);
    require_canonical(b);
    if (a.count == 0 || b.count == 0) {
        return success(big_zero());
    }
    u64 count = static_cast<u64>(a.count) + b.count;
    if (count - 1 > big_limb_limit || !has_capacity(storage, count)) {
        return refused();
    }
    u64* product = storage.data;
    for (u64 i = 0; i < count; i += 1) {
        product[i] = 0;
    }
    for (u32 i = 0; i < a.count; i += 1) {
        u64 carry = 0;
        u128 ai = a.limbs[i];
        for (u32 j = 0; j < b.count; j += 1) {
            u128 term = ai * b.limbs[j] + product[i + j] + carry;
            product[i + j] = static_cast<u64>(term);
            carry = static_cast<u64>(term >> 64);
        }
        product[i + b.count] = carry;
    }
    return finished(product, static_cast<u32>(count), a.negative != b.negative);
}

// Knuth, TAOCP vol. 2, 4.3.1, algorithm D, base 2^64: normalize so the
// divisor's top limb has its top bit set, estimate each quotient digit from
// the top two remainder limbs over the divisor's top limb, correct the
// estimate against the divisor's second limb (at most twice), multiply and
// subtract, and add back in the rare case the estimate was one too large.
Result<BigDivision> big_divide(BigInt a, BigInt b, Span<u64> quotient_storage, Span<u64> remainder_storage, Span<u64> scratch) {
    require_canonical(a);
    require_canonical(b);
    BigDivision division = {big_zero(), big_zero()};
    if (b.count == 0) {
        return failure(Status::invalid, division);
    }
    u64 quotient_capacity = a.count == 0 ? 1 : a.count;
    bool enough = has_capacity(quotient_storage, quotient_capacity) && has_capacity(remainder_storage, b.count) &&
                  has_capacity(scratch, static_cast<u64>(a.count) + b.count + 2);
    if (!enough) {
        return failure(Status::limit, division);
    }
    bool quotient_negative = a.negative != b.negative;
    if (compare_limbs(a.limbs, a.count, b.limbs, b.count) < 0) {
        copy_limbs(remainder_storage.data, a.limbs, a.count);
        division.remainder = make_big(remainder_storage.data, a.count, a.negative);
        return success(division);
    }
    if (b.count == 1) {
        u64 remainder = divide_by_limb(quotient_storage.data, a.limbs, a.count, b.limbs[0]);
        division.quotient = make_big(quotient_storage.data, a.count, quotient_negative);
        remainder_storage.data[0] = remainder;
        division.remainder = make_big(remainder_storage.data, 1, a.negative);
        return success(division);
    }
    u32 n = b.count;
    u32 m = a.count - n;
    u32 shift = leading_zeros(b.limbs[n - 1]);
    u64* v = scratch.data;
    u64* u = scratch.data + (n + 1);
    shift_left_limbs(v, b.limbs, n, shift);
    shift_left_limbs(u, a.limbs, a.count, shift);
    u64* q = quotient_storage.data;
    u64 v_top = v[n - 1];
    u64 v_next = v[n - 2];
    u32 j = m + 1;
    while (j > 0) {
        j -= 1;
        u128 numerator = (static_cast<u128>(u[j + n]) << 64) | u[j + n - 1];
        U128Division estimate = divide_u128(numerator, v_top);
        u128 qhat = estimate.quotient;
        u128 rhat = estimate.remainder;
        while (qhat >= limb_base || qhat * v_next > ((rhat << 64) | u[j + n - 2])) {
            qhat -= 1;
            rhat += v_top;
            if (rhat >= limb_base) {
                break;
            }
        }
        u64 carry = 0;
        u64 borrow = 0;
        for (u32 i = 0; i < n; i += 1) {
            u128 product = qhat * v[i] + carry;
            carry = static_cast<u64>(product >> 64);
            u64 low = static_cast<u64>(product);
            u64 limb = u[i + j];
            u64 difference = limb - low - borrow;
            bool next_borrow = limb < low || (limb - low) < borrow;
            u[i + j] = difference;
            borrow = next_borrow ? 1 : 0;
        }
        u64 top = u[j + n];
        u128 owed = static_cast<u128>(carry) + borrow;
        bool went_negative = static_cast<u128>(top) < owed;
        u[j + n] = top - static_cast<u64>(owed);
        if (went_negative) {
            qhat -= 1;
            u64 add_carry = 0;
            for (u32 i = 0; i < n; i += 1) {
                u128 sum = static_cast<u128>(u[i + j]) + v[i] + add_carry;
                u[i + j] = static_cast<u64>(sum);
                add_carry = static_cast<u64>(sum >> 64);
            }
            u[j + n] += add_carry;
        }
        q[j] = static_cast<u64>(qhat);
    }
    // The remainder is u[0..n) shifted back right; u[n] is zero by now.
    u64* r = remainder_storage.data;
    for (u32 i = 0; i < n; i += 1) {
        r[i] = shift == 0 ? u[i] : ((u[i] >> shift) | (u[i + 1] << (64 - shift)));
    }
    division.quotient = make_big(q, m + 1, quotient_negative);
    division.remainder = make_big(r, n, a.negative);
    return success(division);
}

// ---- Shifts and comparison ---------------------------------------------------------------

Result<BigInt> big_shift_left(BigInt a, u32 bits, Span<u64> storage) {
    require_canonical(a);
    if (a.count == 0) {
        return success(big_zero());
    }
    u32 limb_shift = bits / 64;
    u32 bit_shift = bits % 64;
    u64 count = static_cast<u64>(a.count) + limb_shift + 1;
    if (count - 1 > big_limb_limit || !has_capacity(storage, count)) {
        return refused();
    }
    u64* r = storage.data;
    for (u32 i = 0; i < limb_shift; i += 1) {
        r[i] = 0;
    }
    shift_left_limbs(r + limb_shift, a.limbs, a.count, bit_shift);
    return finished(r, static_cast<u32>(count), a.negative);
}

Result<BigInt> big_shift_right(BigInt a, u32 bits, Span<u64> storage) {
    require_canonical(a);
    if (!has_capacity(storage, a.count)) {
        return refused();
    }
    u32 limb_shift = bits / 64;
    u32 bit_shift = bits % 64;
    if (limb_shift >= a.count) {
        return success(big_zero());
    }
    u32 count = a.count - limb_shift;
    u64* r = storage.data;
    for (u32 i = 0; i < count; i += 1) {
        u64 low = a.limbs[i + limb_shift];
        u64 high = (bit_shift != 0 && i + limb_shift + 1 < a.count) ? a.limbs[i + limb_shift + 1] << (64 - bit_shift) : 0;
        r[i] = bit_shift == 0 ? low : ((low >> bit_shift) | high);
    }
    return success(make_big(r, count, a.negative));
}

i32 big_compare_magnitude(BigInt a, BigInt b) {
    require_canonical(a);
    require_canonical(b);
    return compare_limbs(a.limbs, a.count, b.limbs, b.count);
}

i32 big_compare(BigInt a, BigInt b) {
    require_canonical(a);
    require_canonical(b);
    if (a.negative != b.negative) {
        return a.negative ? -1 : 1;
    }
    i32 order = compare_limbs(a.limbs, a.count, b.limbs, b.count);
    if (a.negative) {
        order = -order;
    }
    return order;
}

// ---- Decimal text ---------------------------------------------------------------------------

// n digits need at most n * log2(10) + 1 < n * 3322 / 1000 + 1 bits.
u32 big_decimal_capacity(usize text_bytes) {
    u64 bits = static_cast<u64>(text_bytes) * 3322 / 1000 + 1;
    u64 limbs = bits / 64 + 2;
    u64 bound = static_cast<u64>(big_limb_limit) + 2;
    return static_cast<u32>(limbs < bound ? limbs : bound);
}

// Syntax first: an optional '-', then digits with single apostrophes
// between digits. The significant digit count n bounds the value below by
// 10^(n-1) >= 2^((n-1) * 3321 / 1000), which refuses an oversized text
// before any arithmetic. Digits are taken 19 at a time: value = value * 10^k
// + chunk.
Result<BigInt> big_from_decimal(Bytes text, Span<u64> storage) {
    usize position = 0;
    bool negative = false;
    if (text.count > 0 && text[0] == '-') {
        negative = true;
        position = 1;
    }
    usize digits = 0;
    usize significant = 0;
    bool previous_digit = false;
    for (usize i = position; i < text.count; i += 1) {
        u8 c = text[i];
        if (c == '\'') {
            if (!previous_digit) {
                return failure(Status::invalid, big_zero());
            }
            previous_digit = false;
            continue;
        }
        if (!is_digit(c)) {
            return failure(Status::invalid, big_zero());
        }
        digits += 1;
        if (significant > 0 || c != '0') {
            significant += 1;
        }
        previous_digit = true;
    }
    if (digits == 0 || !previous_digit) {
        return failure(Status::invalid, big_zero());
    }
    if (significant == 0) {
        return success(big_zero());
    }
    u64 limit_bits = static_cast<u64>(big_limb_limit) * 64;
    u64 least_bits = static_cast<u64>(significant - 1) * 3321 / 1000;
    u32 capacity = big_decimal_capacity(text.count);
    if (least_bits >= limit_bits || !has_capacity(storage, capacity)) {
        return refused();
    }
    u64* limbs = storage.data;
    u32 count = 0;
    u64 chunk = 0;
    u32 chunk_digits = 0;
    bool started = false;
    for (usize i = position; i <= text.count; i += 1) {
        bool at_end = i == text.count;
        if (!at_end) {
            u8 c = text[i];
            if (c == '\'') {
                continue;
            }
            if (!started && c == '0') {
                continue;
            }
            started = true;
            chunk = chunk * 10 + static_cast<u64>(c - '0');
            chunk_digits += 1;
        }
        if (chunk_digits == 19 || (at_end && chunk_digits > 0)) {
            u64 scale = chunk_digits == 19 ? ten_to_19 : power_of_ten(chunk_digits);
            u64 carry = chunk;
            for (u32 k = 0; k < count; k += 1) {
                u128 term = static_cast<u128>(limbs[k]) * scale + carry;
                limbs[k] = static_cast<u64>(term);
                carry = static_cast<u64>(term >> 64);
            }
            if (carry != 0) {
                require(count < capacity, MIR_SITE);
                limbs[count] = carry;
                count += 1;
            }
            chunk = 0;
            chunk_digits = 0;
        }
    }
    return finished(limbs, count, negative);
}

// Repeated division of a copy by 10^19 collects base-10^19 digits from the
// least significant; the most significant is written plainly and the rest
// with 19 digits each. Each limb holds fewer than 64 / log2(10^19) = 1.014
// such digits, so 2 * count + 1 slots suffice.
Result<usize> big_to_decimal(BigInt value, MutableBytes out, Span<u64> scratch) {
    require_canonical(value);
    if (value.count == 0) {
        if (out.count < 1) {
            return failure(Status::limit, usize{1});
        }
        out.data[0] = '0';
        return success(usize{1});
    }
    u64 chunk_capacity = 2 * static_cast<u64>(value.count) + 1;
    if (!has_capacity(scratch, static_cast<u64>(value.count) + chunk_capacity)) {
        return failure(Status::limit, usize{0});
    }
    u64* work = scratch.data;
    u64* chunks = scratch.data + value.count;
    copy_limbs(work, value.limbs, value.count);
    u32 chunk_count = 0;
    u32 count = value.count;
    while (count > 0) {
        u64 remainder = divide_by_limb(work, work, count, ten_to_19);
        require(chunk_count < chunk_capacity, MIR_SITE);
        chunks[chunk_count] = remainder;
        chunk_count += 1;
        count = trimmed_count(work, count);
    }
    u32 top_length = decimal_length(chunks[chunk_count - 1]);
    usize length = (value.negative ? 1 : 0) + top_length + static_cast<usize>(19) * (chunk_count - 1);
    if (out.count < length) {
        return failure(Status::limit, length);
    }
    u8* at = out.data;
    if (value.negative) {
        *at = '-';
        at += 1;
    }
    write_digits(at, chunks[chunk_count - 1], top_length);
    at += top_length;
    u32 i = chunk_count - 1;
    while (i > 0) {
        i -= 1;
        write_digits(at, chunks[i], 19);
        at += 19;
    }
    return success(length);
}

} // namespace mir::core
