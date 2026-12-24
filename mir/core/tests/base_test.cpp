// Tests of MIR.Core module 1, `base`. Each test covers a class of fault:
// arithmetic at and across the boundaries of the type, every alignment, every
// bit position, every offset and shift in a stated range, overlap in both
// directions, total ordering, span bounds including wrapping requests, atomic
// member semantics, and the table hash against hand-derived reference values
// and for independence from address and from bytes outside its input.

#include "mir/core/test.hpp"

namespace mir::core {

namespace {

// ---- Checked arithmetic ----------------------------------------------------

template <typename T>
[[nodiscard]] bool gives(Result<T> result, T value) {
    return result.status == Status::ok && result.value == value;
}

// The header promises `limit` and a zero value on overflow.
template <typename T>
[[nodiscard]] bool overflows(Result<T> result) {
    return result.status == Status::limit && result.value == 0;
}

template <typename T>
void check_add(Test& test) {
    T zero = 0;
    T one = 1;
    T two = 2;
    T top = static_cast<T>(~zero);
    T below_top = top - one;
    MIR_CHECK(test, gives(add(zero, zero), zero));
    MIR_CHECK(test, gives(add(zero, one), one));
    MIR_CHECK(test, gives(add(top, zero), top));
    MIR_CHECK(test, gives(add(zero, top), top));
    MIR_CHECK(test, gives(add(below_top, one), top));
    MIR_CHECK(test, gives(add(one, below_top), top));
    MIR_CHECK(test, overflows(add(top, one)));
    MIR_CHECK(test, overflows(add(one, top)));
    MIR_CHECK(test, overflows(add(below_top, two)));
    MIR_CHECK(test, overflows(add(top, top)));
    MIR_CHECK(test, overflows(add(below_top, below_top)));
}

template <typename T>
void check_sub(Test& test) {
    T zero = 0;
    T one = 1;
    T top = static_cast<T>(~zero);
    T below_top = top - one;
    MIR_CHECK(test, gives(sub(zero, zero), zero));
    MIR_CHECK(test, gives(sub(one, zero), one));
    MIR_CHECK(test, gives(sub(one, one), zero));
    MIR_CHECK(test, gives(sub(top, top), zero));
    MIR_CHECK(test, gives(sub(top, below_top), one));
    MIR_CHECK(test, gives(sub(top, one), below_top));
    MIR_CHECK(test, gives(sub(top, zero), top));
    MIR_CHECK(test, overflows(sub(zero, one)));
    MIR_CHECK(test, overflows(sub(zero, top)));
    MIR_CHECK(test, overflows(sub(below_top, top)));
    MIR_CHECK(test, overflows(sub(one, top)));
}

template <typename T>
void check_mul(Test& test) {
    T zero = 0;
    T one = 1;
    T two = 2;
    T top = static_cast<T>(~zero);
    T below_top = top - one;
    T half = top >> 1;
    MIR_CHECK(test, gives(mul(zero, top), zero));
    MIR_CHECK(test, gives(mul(top, zero), zero));
    MIR_CHECK(test, gives(mul(one, top), top));
    MIR_CHECK(test, gives(mul(top, one), top));
    MIR_CHECK(test, gives(mul(one, below_top), below_top));
    MIR_CHECK(test, gives(mul(two, half), below_top));
    MIR_CHECK(test, overflows(mul(two, half + one)));
    MIR_CHECK(test, overflows(mul(top, two)));
    MIR_CHECK(test, overflows(mul(top, top)));
    MIR_CHECK(test, overflows(mul(below_top, below_top)));
    // Powers of two: 2^k * (2^(64-k) - 1) = 2^64 - 2^k fits; one more of the
    // second factor makes 2^64, the first product that does not.
    for (u32 k = 1; k < 64; k += 1) {
        T factor = one << k;
        T fits = (one << (64 - k)) - one;
        MIR_CHECK(test, gives(mul(factor, fits), factor * fits));
        MIR_CHECK(test, overflows(mul(factor, fits + one)));
        MIR_CHECK(test, overflows(mul(fits + one, factor)));
    }
    // Other factors: q = floor((2^64 - 1) / a) is the largest second factor
    // whose product fits, by the definition of the quotient; q + 1 crosses.
    T factors[] = {3, 5, 7, 10, 255, 257, 65535, 65537, 1000003, 0xffffffff, 0x100000001, 0x123456789};
    for (usize index = 0; index < sizeof(factors) / sizeof(factors[0]); index += 1) {
        T factor = factors[index];
        T largest = top / factor;
        MIR_CHECK(test, gives(mul(factor, largest), factor * largest));
        MIR_CHECK(test, gives(mul(largest, factor), factor * largest));
        MIR_CHECK(test, overflows(mul(factor, largest + one)));
        MIR_CHECK(test, overflows(mul(largest + one, factor)));
    }
}

void test_add_u64(Test& test) { check_add<u64>(test); }
void test_add_usize(Test& test) { check_add<usize>(test); }
void test_sub_u64(Test& test) { check_sub<u64>(test); }
void test_sub_usize(Test& test) { check_sub<usize>(test); }
void test_mul_u64(Test& test) { check_mul<u64>(test); }
void test_mul_usize(Test& test) { check_mul<usize>(test); }

void test_power_of_two(Test& test) {
    MIR_CHECK(test, !is_power_of_two(0));
    MIR_CHECK(test, !is_power_of_two(~static_cast<u64>(0)));
    for (u32 k = 0; k < 64; k += 1) {
        u64 power = static_cast<u64>(1) << k;
        MIR_CHECK(test, is_power_of_two(power));
        if (k >= 2) {
            MIR_CHECK(test, !is_power_of_two(power - 1));
        }
        if (k >= 1) {
            MIR_CHECK(test, !is_power_of_two(power + 1));
        }
    }
}

// ---- Alignment -------------------------------------------------------------

// The reference rounds by division, independent of the mask method:
// down = floor(v / a) * a; up = down when a divides v, else down + a, which is
// `limit` when it exceeds the maximum.
void check_alignment(Test& test, usize value, usize alignment) {
    usize top = ~static_cast<usize>(0);
    usize down = (value / alignment) * alignment;
    MIR_CHECK(test, align_down(value, alignment) == down);
    Result<usize> up = align_up(value, alignment);
    if (value % alignment == 0) {
        MIR_CHECK(test, gives(up, value));
        return;
    }
    if (down > top - alignment) {
        MIR_CHECK(test, up.status == Status::limit);
        return;
    }
    MIR_CHECK(test, gives(up, down + alignment));
}

void test_alignment(Test& test) {
    usize top = ~static_cast<usize>(0);
    u32 limits_seen = 0;
    for (u32 k = 0; k < 64; k += 1) {
        usize alignment = static_cast<usize>(1) << k;
        usize values[] = {0, alignment - 1, alignment, alignment + 1, top - alignment, top - alignment + 1, top - 1, top};
        for (usize index = 0; index < sizeof(values) / sizeof(values[0]); index += 1) {
            check_alignment(test, values[index], alignment);
            Result<usize> up = align_up(values[index], alignment);
            if (up.status == Status::limit) {
                limits_seen += 1;
            }
        }
    }
    // Alignment 2^k with k >= 1 cannot round the maximum up: 63 alignments.
    MIR_CHECK(test, limits_seen >= 63);
    MIR_CHECK(test, align_up(top, 2).status == Status::limit);
    MIR_CHECK(test, gives(align_up(top, 1), top));
    MIR_CHECK(test, gives(align_up(1, static_cast<usize>(1) << 63), static_cast<usize>(1) << 63));
    MIR_CHECK(test, align_up((static_cast<usize>(1) << 63) + 1, static_cast<usize>(1) << 63).status == Status::limit);
}

// ---- Bit counts and byte order ---------------------------------------------

void test_bit_counts(Test& test) {
    MIR_CHECK(test, leading_zeros(0) == 64);
    MIR_CHECK(test, trailing_zeros(0) == 64);
    MIR_CHECK(test, population(0) == 0);
    u64 all = ~static_cast<u64>(0);
    for (u32 k = 0; k < 64; k += 1) {
        u64 bit = static_cast<u64>(1) << k;
        MIR_CHECK(test, leading_zeros(bit) == 63 - k);
        MIR_CHECK(test, trailing_zeros(bit) == k);
        MIR_CHECK(test, population(bit) == 1);
    }
    // Low prefixes: the low `ones` bits set. High prefixes: the high `ones`
    // bits set.
    for (u32 ones = 1; ones <= 64; ones += 1) {
        u64 low = all >> (64 - ones);
        u64 high = all << (64 - ones);
        MIR_CHECK(test, leading_zeros(low) == 64 - ones);
        MIR_CHECK(test, trailing_zeros(low) == 0);
        MIR_CHECK(test, population(low) == ones);
        MIR_CHECK(test, leading_zeros(high) == 0);
        MIR_CHECK(test, trailing_zeros(high) == 64 - ones);
        MIR_CHECK(test, population(high) == ones);
    }
}

void test_byte_swap(Test& test) {
    u16 narrow = 0x0102;
    u32 middle = 0x01020304;
    u64 wide = 0x0102030405060708;
    MIR_CHECK(test, byte_swap(narrow) == 0x0201);
    MIR_CHECK(test, byte_swap(middle) == 0x04030201);
    MIR_CHECK(test, byte_swap(wide) == 0x0807060504030201);
    MIR_CHECK(test, byte_swap(byte_swap(narrow)) == narrow);
    MIR_CHECK(test, byte_swap(byte_swap(middle)) == middle);
    MIR_CHECK(test, byte_swap(byte_swap(wide)) == wide);
}

// The value of `width` bytes at `at` assembled one byte at a time.
[[nodiscard]] u64 assemble_le(const u8* at, u32 width) {
    u64 value = 0;
    for (u32 index = 0; index < width; index += 1) {
        value |= static_cast<u64>(at[index]) << (8 * index);
    }
    return value;
}

[[nodiscard]] u64 assemble_be(const u8* at, u32 width) {
    u64 value = 0;
    for (u32 index = 0; index < width; index += 1) {
        value = (value << 8) | static_cast<u64>(at[index]);
    }
    return value;
}

// Fills `bytes` with a pattern whose bytes differ pairwise over 256 bytes
// (37 is odd, so i -> 37 i + seed is a bijection modulo 256).
void fill_pattern(MutableBytes bytes, u32 seed) {
    for (usize index = 0; index < bytes.count; index += 1) {
        bytes[index] = static_cast<u8>(37 * index + seed);
    }
}

void test_loads(Test& test) {
    u8 buffer[32] = {};
    MutableBytes view = {buffer, sizeof(buffer)};
    fill_pattern(view, 11);
    for (u32 offset = 0; offset < 16; offset += 1) {
        const u8* at = buffer + offset;
        MIR_CHECK(test, load_le16(at) == assemble_le(at, 2));
        MIR_CHECK(test, load_le32(at) == assemble_le(at, 4));
        MIR_CHECK(test, load_le64(at) == assemble_le(at, 8));
        MIR_CHECK(test, load_be16(at) == assemble_be(at, 2));
        MIR_CHECK(test, load_be32(at) == assemble_be(at, 4));
        MIR_CHECK(test, load_be64(at) == assemble_be(at, 8));
    }
}

// After a store of `width` bytes at `offset`, the bytes outside the store
// still hold `sentinel`.
[[nodiscard]] bool untouched_outside(const u8* buffer, usize size, u32 offset, u32 width, u8 sentinel) {
    for (usize index = 0; index < size; index += 1) {
        bool inside = index >= offset && index < offset + width;
        if (!inside && buffer[index] != sentinel) {
            return false;
        }
    }
    return true;
}

void test_stores(Test& test) {
    u8 sentinel = 0xee;
    u64 value = 0x8877665544332211;
    u8 buffer[32] = {};
    MutableBytes view = {buffer, sizeof(buffer)};
    for (u32 offset = 0; offset < 16; offset += 1) {
        u8* at = buffer + offset;

        fill(view, sentinel);
        store_le16(at, static_cast<u16>(value));
        MIR_CHECK(test, assemble_le(at, 2) == static_cast<u16>(value));
        MIR_CHECK(test, load_le16(at) == static_cast<u16>(value));
        MIR_CHECK(test, untouched_outside(buffer, sizeof(buffer), offset, 2, sentinel));

        fill(view, sentinel);
        store_le32(at, static_cast<u32>(value));
        MIR_CHECK(test, assemble_le(at, 4) == static_cast<u32>(value));
        MIR_CHECK(test, load_le32(at) == static_cast<u32>(value));
        MIR_CHECK(test, untouched_outside(buffer, sizeof(buffer), offset, 4, sentinel));

        fill(view, sentinel);
        store_le64(at, value);
        MIR_CHECK(test, assemble_le(at, 8) == value);
        MIR_CHECK(test, load_le64(at) == value);
        MIR_CHECK(test, untouched_outside(buffer, sizeof(buffer), offset, 8, sentinel));

        fill(view, sentinel);
        store_be16(at, static_cast<u16>(value));
        MIR_CHECK(test, assemble_be(at, 2) == static_cast<u16>(value));
        MIR_CHECK(test, load_be16(at) == static_cast<u16>(value));
        MIR_CHECK(test, untouched_outside(buffer, sizeof(buffer), offset, 2, sentinel));

        fill(view, sentinel);
        store_be32(at, static_cast<u32>(value));
        MIR_CHECK(test, assemble_be(at, 4) == static_cast<u32>(value));
        MIR_CHECK(test, load_be32(at) == static_cast<u32>(value));
        MIR_CHECK(test, untouched_outside(buffer, sizeof(buffer), offset, 4, sentinel));

        fill(view, sentinel);
        store_be64(at, value);
        MIR_CHECK(test, assemble_be(at, 8) == value);
        MIR_CHECK(test, load_be64(at) == value);
        MIR_CHECK(test, untouched_outside(buffer, sizeof(buffer), offset, 8, sentinel));
    }
}

// ---- Byte ranges -----------------------------------------------------------

void test_copy(Test& test) {
    u8 source_bytes[32] = {};
    u8 destination_bytes[40] = {};
    MutableBytes source_view = {source_bytes, sizeof(source_bytes)};
    fill_pattern(source_view, 3);
    MutableBytes destination = {destination_bytes, sizeof(destination_bytes)};
    for (usize count = 0; count <= sizeof(source_bytes); count += 1) {
        fill(destination, 0x5a);
        Bytes source = {source_bytes, count};
        copy(destination, source);
        bool copied = true;
        for (usize index = 0; index < sizeof(destination_bytes); index += 1) {
            u8 expected = 0x5a;
            if (index < count) {
                expected = source_bytes[index];
            }
            copied = copied && destination_bytes[index] == expected;
        }
        MIR_CHECK(test, copied);
    }
    // Empty spans with null data make no call.
    MutableBytes no_destination = {nullptr, 0};
    Bytes no_source = {nullptr, 0};
    copy(no_destination, no_source);
    copy(destination, no_source);
    // Adjacent ranges of one buffer are disjoint, in both orders.
    u8 joined[16] = {};
    MutableBytes joined_view = {joined, sizeof(joined)};
    fill_pattern(joined_view, 9);
    u8 original[16] = {};
    MutableBytes original_view = {original, sizeof(original)};
    copy(original_view, joined_view);
    MutableBytes upper = {joined + 8, 8};
    Bytes lower = {joined, 8};
    copy(upper, lower);
    MIR_CHECK(test, equal(Bytes{joined + 8, 8}, Bytes{original, 8}));
    copy(joined_view, Bytes{joined + 8, 8});
    MIR_CHECK(test, equal(Bytes{joined, 8}, Bytes{original, 8}));
}

void test_move_bytes(Test& test) {
    u8 original[64] = {};
    u8 work[64] = {};
    MutableBytes original_view = {original, sizeof(original)};
    MutableBytes work_view = {work, sizeof(work)};
    fill_pattern(original_view, 17);
    usize count = 32;
    for (usize shift = 1; shift <= 16; shift += 1) {
        // Forward overlap: the destination starts after the source.
        copy(work_view, original_view);
        MutableBytes later = {work + shift, count};
        Bytes earlier = {work, count};
        move_bytes(later, earlier);
        bool forward = true;
        for (usize index = 0; index < sizeof(work); index += 1) {
            u8 expected = original[index];
            if (index >= shift && index < shift + count) {
                expected = original[index - shift];
            }
            forward = forward && work[index] == expected;
        }
        MIR_CHECK(test, forward);

        // Backward overlap: the destination starts before the source.
        copy(work_view, original_view);
        MutableBytes front = {work, count};
        Bytes behind = {work + shift, count};
        move_bytes(front, behind);
        bool backward = true;
        for (usize index = 0; index < sizeof(work); index += 1) {
            u8 expected = original[index];
            if (index < count) {
                expected = original[index + shift];
            }
            backward = backward && work[index] == expected;
        }
        MIR_CHECK(test, backward);
    }
    // A complete overlap is the identity; an empty move makes no call.
    copy(work_view, original_view);
    move_bytes(work_view, work_view);
    MIR_CHECK(test, equal(work_view, original_view));
    MutableBytes no_destination = {nullptr, 0};
    Bytes no_source = {nullptr, 0};
    move_bytes(no_destination, no_source);
}

void test_fill(Test& test) {
    u8 buffer[24] = {};
    for (usize count = 0; count <= 16; count += 1) {
        MutableBytes whole = {buffer, sizeof(buffer)};
        fill(whole, 0x11);
        MutableBytes part = {buffer + 4, count};
        fill(part, 0xc3);
        bool filled = true;
        for (usize index = 0; index < sizeof(buffer); index += 1) {
            u8 expected = 0x11;
            if (index >= 4 && index < 4 + count) {
                expected = 0xc3;
            }
            filled = filled && buffer[index] == expected;
        }
        MIR_CHECK(test, filled);
    }
    MutableBytes nothing = {nullptr, 0};
    fill(nothing, 0xff);
}

void test_equal(Test& test) {
    u8 a[4] = {1, 2, 3, 4};
    u8 b[4] = {1, 2, 3, 4};
    u8 c[4] = {1, 2, 3, 5};
    Bytes empty_null = {nullptr, 0};
    Bytes empty_here = {a, 0};
    MIR_CHECK(test, equal(Bytes{a, 4}, Bytes{b, 4}));
    MIR_CHECK(test, !equal(Bytes{a, 4}, Bytes{c, 4}));
    MIR_CHECK(test, equal(Bytes{a, 3}, Bytes{c, 3}));
    MIR_CHECK(test, !equal(Bytes{a, 3}, Bytes{b, 4}));
    MIR_CHECK(test, !equal(Bytes{a, 4}, Bytes{b, 3}));
    MIR_CHECK(test, equal(empty_null, empty_here));
    MIR_CHECK(test, equal(empty_here, empty_null));
    MIR_CHECK(test, !equal(empty_null, Bytes{a, 1}));
}

void test_compare(Test& test) {
    // A strictly ascending list by the documented order (unsigned bytes, then
    // shorter first); every pair must compare as their positions do, which
    // covers reflexivity, antisymmetry, transitivity, prefixes and signedness.
    u8 zero_one[1] = {0x00};
    u8 zero_two[2] = {0x00, 0x00};
    u8 a[1] = {0x61};
    u8 ab[2] = {0x61, 0x62};
    u8 abc[3] = {0x61, 0x62, 0x63};
    u8 abd[3] = {0x61, 0x62, 0x64};
    u8 b[1] = {0x62};
    u8 below_sign[1] = {0x7f};
    u8 sign[1] = {0x80};
    u8 sign_then_zero[2] = {0x80, 0x00};
    u8 top[1] = {0xff};
    Bytes ordered[] = {
        {nullptr, 0},
        {zero_one, 1},
        {zero_two, 2},
        {a, 1},
        {ab, 2},
        {abc, 3},
        {abd, 3},
        {b, 1},
        {below_sign, 1},
        {sign, 1},
        {sign_then_zero, 2},
        {top, 1},
    };
    usize count = sizeof(ordered) / sizeof(ordered[0]);
    for (usize i = 0; i < count; i += 1) {
        for (usize j = 0; j < count; j += 1) {
            i32 expected = 0;
            if (i < j) {
                expected = -1;
            }
            if (i > j) {
                expected = 1;
            }
            MIR_CHECK(test, compare(ordered[i], ordered[j]) == expected);
            MIR_CHECK(test, equal(ordered[i], ordered[j]) == (i == j));
        }
    }
    // The same bytes at different addresses compare equal; the empty range
    // with data compares equal to the one without.
    u8 abc_again[3] = {0x61, 0x62, 0x63};
    MIR_CHECK(test, compare(Bytes{abc, 3}, Bytes{abc_again, 3}) == 0);
    MIR_CHECK(test, compare(Bytes{abc, 0}, Bytes{nullptr, 0}) == 0);
}

// ---- Spans -----------------------------------------------------------------

void test_span_bounds(Test& test) {
    u32 values[8] = {10, 11, 12, 13, 14, 15, 16, 17};
    usize count = 8;
    Span<u32> span = {values, count};
    for (usize n = 0; n <= count + 1; n += 1) {
        Result<Span<u32>> head = span.first(n);
        Result<Span<u32>> tail = span.last(n);
        if (n <= count) {
            MIR_CHECK(test, head.status == Status::ok && head.value.data == values && head.value.count == n);
            MIR_CHECK(test, tail.status == Status::ok && tail.value.data == values + (count - n) && tail.value.count == n);
        } else {
            MIR_CHECK(test, head.status == Status::limit && head.value.data == nullptr && head.value.count == 0);
            MIR_CHECK(test, tail.status == Status::limit && tail.value.data == nullptr && tail.value.count == 0);
        }
    }
    for (usize offset = 0; offset <= count + 1; offset += 1) {
        for (usize n = 0; n <= count + 1; n += 1) {
            Result<Span<u32>> part = span.slice(offset, n);
            bool fits = offset <= count && n <= count - offset;
            if (fits) {
                MIR_CHECK(test, part.status == Status::ok && part.value.data == values + offset && part.value.count == n);
            } else {
                MIR_CHECK(test, part.status == Status::limit && part.value.data == nullptr && part.value.count == 0);
            }
        }
    }
    // Requests whose end offset + n wraps past zero.
    usize top = ~static_cast<usize>(0);
    MIR_CHECK(test, span.slice(1, top).status == Status::limit);
    MIR_CHECK(test, span.slice(2, top - 1).status == Status::limit);
    MIR_CHECK(test, span.slice(count, top).status == Status::limit);
    MIR_CHECK(test, span.slice(top, 1).status == Status::limit);
    MIR_CHECK(test, span.slice(top, 0).status == Status::limit);
    MIR_CHECK(test, span.first(top).status == Status::limit);
    MIR_CHECK(test, span.last(top).status == Status::limit);
    // The empty span: every zero-length request succeeds.
    Span<u32> empty = {nullptr, 0};
    MIR_CHECK(test, empty.first(0).status == Status::ok);
    MIR_CHECK(test, empty.last(0).status == Status::ok);
    MIR_CHECK(test, empty.slice(0, 0).status == Status::ok);
    MIR_CHECK(test, empty.slice(0, 1).status == Status::limit);
    MIR_CHECK(test, empty.slice(1, 0).status == Status::limit);
    // The subscript and the read-only view address the same elements.
    Span<const u32> view = span;
    MIR_CHECK(test, view.data == values && view.count == count);
    MIR_CHECK(test, span[0] == 10 && span[7] == 17 && view[3] == 13);
    span[3] = 23;
    MIR_CHECK(test, values[3] == 23);
    Bytes text = literal("abc");
    MIR_CHECK(test, text.count == 3 && text[0] == 0x61 && text[2] == 0x63);
    MIR_CHECK(test, literal("").count == 0);
}

struct FirstTable {
    u8 unused;
};

void test_handles_and_results(Test& test) {
    Id<FirstTable> zero = {0};
    Id<FirstTable> one = {1};
    Id<FirstTable> one_again = {1};
    MIR_CHECK(test, one == one_again && !(one != one_again));
    MIR_CHECK(test, zero != one && !(zero == one));
    MIR_CHECK(test, zero < one && !(one < zero) && !(one < one_again));
    Result<u32> made = success(static_cast<u32>(7));
    MIR_CHECK(test, made.status == Status::ok && made.value == 7);
    Result<u32> refused = failure<u32>(Status::busy);
    MIR_CHECK(test, refused.status == Status::busy && refused.value == 0);
    Result<u32> sized = failure(Status::limit, static_cast<u32>(64));
    MIR_CHECK(test, sized.status == Status::limit && sized.value == 64);
    MIR_CHECK(test, minimum(3, 5) == 3 && minimum(5, 3) == 3 && maximum(3, 5) == 5 && maximum(5, 3) == 5);
    MIR_CHECK(test, minimum(4, 4) == 4 && maximum(4, 4) == 4);
    // No trap has been raised in a process that is still running tests.
    MIR_CHECK(test, last_trap().count == 0);
}

// ---- Atomics ---------------------------------------------------------------

template <typename T>
void check_atomic(Test& test) {
    Atomic<T> word = {5};
    MIR_CHECK(test, word.load(MemoryOrder::relaxed) == 5);
    MIR_CHECK(test, word.load(MemoryOrder::acquire) == 5);
    word.store(7, MemoryOrder::release);
    MIR_CHECK(test, word.load(MemoryOrder::sequential) == 7);
    word.store(8, MemoryOrder::relaxed);
    word.store(7, MemoryOrder::sequential);
    T previous = word.exchange(9, MemoryOrder::acquire_release);
    MIR_CHECK(test, previous == 7 && word.load(MemoryOrder::relaxed) == 9);

    T expected = 9;
    bool swapped = word.compare_exchange(expected, 11, MemoryOrder::acquire_release, MemoryOrder::acquire);
    MIR_CHECK(test, swapped && expected == 9 && word.load(MemoryOrder::relaxed) == 11);
    // A failing compare-exchange leaves the word and reports its value.
    expected = 3;
    swapped = word.compare_exchange(expected, 13, MemoryOrder::sequential, MemoryOrder::sequential);
    MIR_CHECK(test, !swapped && expected == 11 && word.load(MemoryOrder::relaxed) == 11);
    expected = 4;
    swapped = word.compare_exchange(expected, 13, MemoryOrder::relaxed, MemoryOrder::relaxed);
    MIR_CHECK(test, !swapped && expected == 11 && word.load(MemoryOrder::relaxed) == 11);

    MIR_CHECK(test, word.fetch_add(4, MemoryOrder::relaxed) == 11 && word.load(MemoryOrder::relaxed) == 15);
    MIR_CHECK(test, word.fetch_sub(5, MemoryOrder::acquire_release) == 15 && word.load(MemoryOrder::relaxed) == 10);
    MIR_CHECK(test, word.fetch_or(0x30, MemoryOrder::release) == 10 && word.load(MemoryOrder::relaxed) == 0x3a);
    MIR_CHECK(test, word.fetch_and(0x0f, MemoryOrder::acquire) == 0x3a && word.load(MemoryOrder::relaxed) == 0x0a);
    // Unsigned atomic arithmetic wraps.
    T top = static_cast<T>(~static_cast<T>(0));
    word.store(top, MemoryOrder::relaxed);
    MIR_CHECK(test, word.fetch_add(1, MemoryOrder::relaxed) == top && word.load(MemoryOrder::relaxed) == 0);
    MIR_CHECK(test, word.fetch_sub(1, MemoryOrder::relaxed) == 0 && word.load(MemoryOrder::relaxed) == top);
}

void test_atomic_u32(Test& test) { check_atomic<u32>(test); }
void test_atomic_u64(Test& test) { check_atomic<u64>(test); }
void test_atomic_uptr(Test& test) { check_atomic<uptr>(test); }
void test_atomic_u8(Test& test) { check_atomic<u8>(test); }

// ---- Table hash ------------------------------------------------------------

// Reference values of wyhash final version 4.2 with seed 0 and the default
// secret. The repository publishes no vectors (test_vector.cpp prints its
// values at run time, with seed i for the i-th message), so these were derived
// by hand from the reference algorithm: each 64-by-64-bit product was formed
// from 16-bit limbs and checked modulo 65535 against its operands and its low
// byte against the operands' low bytes. They have not been checked against a
// run of the reference.
//
// The trace of the empty input (s0..s3 are `_wyp`):
//   seed = mix(0 ^ s0, s1): s0 * s1 = 0x18ac9fd4cc746524_d22da4200bdf958d,
//          seed = 0xca813bf4c7abf0a9
//   a = b = 0; a ^= s1 -> 0x8bb84b93962eacc9; b ^= seed -> 0xca813bf4c7abf0a9
//   a * b = 0x6e85f4399beca856_ca6fdd4b900f80b1
//   mix(lo ^ s0 ^ 0, hi ^ s1) = mix(0xe75a50873a63f814, 0xe53dbfaa0dc2049f):
//          product 0xcf2b97c437f1a1ce_5c091d89d71f646c, xor 0x93228a4de0eec5a2
struct HashVector {
    const char* text;
    u64 hash;
};

const HashVector hash_vectors[] = {
    {"", 0x93228a4de0eec5a2},
    {"a", 0xaced12527fe5bff8},
    {"abc", 0x989b4a209c1011c9},
    {"message digest", 0x309ab4c045215e8f},
    {"abcdefghijklmnopqrstuvwxyz", 0xccaeadc12a061176},
};

[[nodiscard]] Bytes text_bytes(const char* text) {
    usize count = 0;
    while (text[count] != 0) {
        count += 1;
    }
    Bytes bytes = {reinterpret_cast<const u8*>(text), count};
    return bytes;
}

void test_table_hash_vectors(Test& test) {
    for (usize index = 0; index < sizeof(hash_vectors) / sizeof(hash_vectors[0]); index += 1) {
        const HashVector& vector = hash_vectors[index];
        MIR_CHECK(test, table_hash(text_bytes(vector.text)) == vector.hash);
    }
    Bytes none = {nullptr, 0};
    MIR_CHECK(test, table_hash(none) == 0x93228a4de0eec5a2);
}

void test_table_hash_u64(Test& test) {
    u64 values[] = {0, 1, 0xff, 0x100, 0xffffffff, 0x100000000, 0x0123456789abcdef, 0x8000000000000000, ~static_cast<u64>(0), 0x6867666564636261};
    u8 bytes[8] = {};
    for (usize index = 0; index < sizeof(values) / sizeof(values[0]); index += 1) {
        store_le64(bytes, values[index]);
        Bytes view = {bytes, 8};
        MIR_CHECK(test, table_hash_u64(values[index]) == table_hash(view));
    }
    // "abcdefgh" read little-endian is 0x6867666564636261.
    MIR_CHECK(test, table_hash_u64(0x6867666564636261) == table_hash(literal("abcdefgh")));
}

// For every length 0..64, the hash of a prefix of one buffer equals the hash
// of the same bytes copied to the very end of a second buffer and to the
// start of a third, each surrounded by different bytes, at different
// alignments. A read outside the input would see different bytes (and, in
// the sanitized build, the end of the second buffer).
void test_table_hash_bounds(Test& test) {
    u8 first[96] = {};
    u8 at_end[64] = {};
    u8 at_start[80] = {};
    MutableBytes first_view = {first, sizeof(first)};
    MutableBytes at_end_view = {at_end, sizeof(at_end)};
    MutableBytes at_start_view = {at_start, sizeof(at_start)};
    fill_pattern(first_view, 101);
    for (usize count = 0; count <= 64; count += 1) {
        Bytes prefix = {first, count};
        u64 expected = table_hash(prefix);

        fill_pattern(at_end_view, 7);
        MutableBytes end_part = {at_end + sizeof(at_end) - count, count};
        copy(end_part, prefix);
        Bytes end_copy = {at_end + sizeof(at_end) - count, count};
        MIR_CHECK(test, table_hash(end_copy) == expected);

        fill_pattern(at_start_view, 211);
        MutableBytes start_part = {at_start + 1, count};
        copy(start_part, prefix);
        Bytes start_copy = {at_start + 1, count};
        MIR_CHECK(test, table_hash(start_copy) == expected);
    }
}

const TestCase base_cases[] = {
    {"base_add_u64", test_add_u64},
    {"base_add_usize", test_add_usize},
    {"base_sub_u64", test_sub_u64},
    {"base_sub_usize", test_sub_usize},
    {"base_mul_u64", test_mul_u64},
    {"base_mul_usize", test_mul_usize},
    {"base_power_of_two", test_power_of_two},
    {"base_alignment", test_alignment},
    {"base_bit_counts", test_bit_counts},
    {"base_byte_swap", test_byte_swap},
    {"base_loads", test_loads},
    {"base_stores", test_stores},
    {"base_copy", test_copy},
    {"base_move_bytes", test_move_bytes},
    {"base_fill", test_fill},
    {"base_equal", test_equal},
    {"base_compare", test_compare},
    {"base_span_bounds", test_span_bounds},
    {"base_handles_and_results", test_handles_and_results},
    {"base_atomic_u32", test_atomic_u32},
    {"base_atomic_u64", test_atomic_u64},
    {"base_atomic_uptr", test_atomic_uptr},
    {"base_atomic_u8", test_atomic_u8},
    {"base_table_hash_vectors", test_table_hash_vectors},
    {"base_table_hash_u64", test_table_hash_u64},
    {"base_table_hash_bounds", test_table_hash_bounds},
};

} // namespace

extern const Span<const TestCase> base_tests = {base_cases, sizeof(base_cases) / sizeof(base_cases[0])};

} // namespace mir::core
