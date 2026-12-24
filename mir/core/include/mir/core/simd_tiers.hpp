#pragma once

// MIR.Core module 6, `simd`: the tier types and the kernel templates written
// once over them. Published beside simd.hpp: src/simd.cpp instantiates the
// scalar and 128-bit tiers, src/simd_avx2.cpp the 256-bit tier (x86-64
// only), and `hash` builds its compression on the same tiers.
//
// A tier names its byte vector `Bytes8`, its 32-bit word vector `Words32`,
// its width in bytes and static operations over them. The operations use the
// generic vector extension only (vector operators, __builtin_memcpy,
// __builtin_memset, __builtin_convertvector), never a target intrinsic, so
// every tier compiles under the baseline instruction set and takes wider
// instructions only where it is inlined into a function that carries a
// `target` attribute. Each operation and each kernel is exact: every tier
// gives the scalar tier's bits for every input.
//
// Operations take vector operands by reference and write their vector result
// through the first parameter. The operations and kernels are compiled
// without AVX everywhere except inside the 256-bit wrappers, and a 256-bit
// vector passed or returned by value between two functions compiled without
// AVX draws Clang's x86-64 ABI diagnostic at the call, an error under
// -Werror. By reference no vector crosses a call boundary, and inlining
// removes the references.
//
// Lane order is memory order: byte i of a vector is lane i, and bit i of a
// mask is lane i. Both MIR architectures are little-endian, so byte i of a
// vector reinterpreted as 64-bit words is byte i % 8 of word i / 8.

#include "mir/core/base.hpp"

namespace mir::core::simd {

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "lane order is memory order only on a little-endian host");

// ---- Byte lanes of a 64-bit word -----------------------------------------

// Bit 7 of every byte.
inline constexpr u64 byte_high_bits = 0x8080808080808080;
// Bits 0 to 6 of every byte.
inline constexpr u64 byte_low_bits = 0x7f7f7f7f7f7f7f7f;
// Bit 0 of every byte.
inline constexpr u64 byte_ones = 0x0101010101010101;
// 2^0 + 2^7 + 2^14 + 2^21 + 2^28 + 2^35 + 2^42 + 2^49.
inline constexpr u64 gather_multiplier = 0x0002040810204081;

// Bit k of the result is bit 8k + 7 of `lane` (the top bit of byte k), for
// k = 0..7; bits 8 and above are zero.
//
// After the mask, signs = sum over k of s_k 2^(8k+7) with s_k in {0, 1}, and
// the product is the sum over k and j = 0..7 of s_k 2^(8k+7+7j). Two partial
// products share an exponent only if 8(k - k') = 7(j' - j): 7 then divides
// k - k', so k - k' is 0 or +-7, and +-7 needs |j' - j| = 8, beyond the range
// of j. Every partial product therefore owns its bit, no addition carries,
// and the product modulo 2^64 is the OR of the partial products below bit 64.
// Writing 8k + 7 + 7j = 7(k + j) + k + 7, the exponent lies in 56..63 exactly
// when k + j = 7 (k + j <= 6 gives at most 55; k + j >= 8 gives at least
// 63 + k, which is 64 or more because k = 0 would need j = 8), and then it is
// 56 + k: the top byte holds s_0..s_7 in order and nothing else.
[[nodiscard]] __attribute__((always_inline)) inline u64 gather_byte_signs(u64 lane) {
    u64 signs = lane & byte_high_bits;
    u64 product = signs * gather_multiplier;
    u64 bits = product >> 56;
    return bits;
}

// ---- Tiers ---------------------------------------------------------------

// Eight byte lanes in one 64-bit word (SWAR). The level `scalar`, and the
// tail of every other tier's kernels.
struct TierScalar {
    using Bytes8 = u64;
    using Words32 = u32;
    static constexpr usize width = 8;

    // The eight bytes at `at`, any alignment.
    __attribute__((always_inline)) static void load(Bytes8& out, const u8* at) {
        __builtin_memcpy(&out, at, sizeof(Bytes8));
    }

    __attribute__((always_inline)) static void splat(Bytes8& out, u8 value) {
        out = static_cast<u64>(value) * byte_ones;
    }

    // 0xff in each lane where `a` and `b` are equal, zero elsewhere.
    //
    // Exact form, with the high bit handled separately: for d = a ^ b,
    // (d & 0x7f..7f) + 0x7f..7f is at most 0xfe in each byte, so no carry
    // leaves a lane, and its bit 7 says the byte's low seven bits are not all
    // zero; or-ing d supplies the byte's own bit 7, and the complement leaves
    // bit 7 set exactly in the zero bytes. The borrow form
    // (d - 0x01..01) & ~d & 0x80..80 is not used: its borrow runs out of a
    // zero byte into the next and can mark a 0x01 byte above a match.
    __attribute__((always_inline)) static void equal(Bytes8& out, const Bytes8& a, const Bytes8& b) {
        u64 difference = a ^ b;
        u64 low_nonzero = (difference & byte_low_bits) + byte_low_bits;
        u64 nonzero = low_nonzero | difference;
        u64 zero = ~nonzero & byte_high_bits;
        out = (zero >> 7) * 0xff;
    }

    // 0xff in each lane x with low <= x <= high (unsigned), zero elsewhere.
    // Requires low <= high.
    //
    // Exact form: t = (x - low) mod 256 and the test t <= high - low, each
    // with bit 7 handled apart from bits 0..6. In (x | 0x80) - (low & 0x7f)
    // every lane is at least 0x80 - 0x7f = 1, so no borrow crosses lanes; its
    // bit 7 is the complement of the borrow out of bits 0..6, and the true bit
    // 7 is x7 ^ low7 ^ borrow, restored by xor with (x ^ ~low) & 0x80. The
    // comparison is the borrow out of bit 7 of (high - low) - t: with b the
    // borrow out of bits 0..6 (the complement of bit 7 of
    // ((high - low) | 0x80) - (t & 0x7f), again lane-local), the borrow out is
    // (~limit7 & t7) | (~(limit7 ^ t7) & b), and the lane is inside when it is
    // zero.
    __attribute__((always_inline)) static void in_range(Bytes8& out, const Bytes8& x, u8 low, u8 high) {
        u64 lows = static_cast<u64>(low) * byte_ones;
        u64 limits = static_cast<u64>(static_cast<u8>(high - low)) * byte_ones;
        u64 raised = x | byte_high_bits;
        u64 partial = raised - (lows & byte_low_bits);
        u64 top = (x ^ ~lows) & byte_high_bits;
        u64 offsets = partial ^ top;
        u64 trial = (limits | byte_high_bits) - (offsets & byte_low_bits);
        u64 below = ~limits & offsets;
        u64 tied = ~(limits ^ offsets) & ~trial;
        u64 outside = (below | tied) & byte_high_bits;
        u64 inside = outside ^ byte_high_bits;
        out = (inside >> 7) * 0xff;
    }

    __attribute__((always_inline)) static void bit_and(Bytes8& out, const Bytes8& a, const Bytes8& b) { out = a & b; }
    __attribute__((always_inline)) static void bit_or(Bytes8& out, const Bytes8& a, const Bytes8& b) { out = a | b; }
    __attribute__((always_inline)) static void bit_xor(Bytes8& out, const Bytes8& a, const Bytes8& b) { out = a ^ b; }
    // a & ~b.
    __attribute__((always_inline)) static void and_not(Bytes8& out, const Bytes8& a, const Bytes8& b) { out = a & ~b; }

    // One bit per lane (bit i for lane i) of a vector whose lanes are 0xff or
    // zero; bits 8 and above are zero.
    [[nodiscard]] __attribute__((always_inline)) static u64 mask(const Bytes8& lanes) {
        u64 bits = gather_byte_signs(lanes);
        return bits;
    }
};

// `vector_bytes` byte lanes in one generic vector: 16 for the level
// `vector128` (SSE2 or NEON), 32 for `vector256` (AVX2, instantiated only
// inside the wrappers of src/simd_avx2.cpp). The operations are those of
// TierScalar, with the same contracts.
template <usize vector_bytes>
struct TierVector {
    static_assert(vector_bytes == 16 || vector_bytes == 32, "the vector tiers are 128 and 256 bits wide");

    using Bytes8 = u8 __attribute__((vector_size(vector_bytes)));
    using Words32 = u32 __attribute__((vector_size(vector_bytes)));
    static constexpr usize width = vector_bytes;
    // The 64-bit words of one vector, for `mask`.
    static constexpr usize words = vector_bytes / 8;

    __attribute__((always_inline)) static void load(Bytes8& out, const u8* at) {
        __builtin_memcpy(&out, at, sizeof(Bytes8));
    }

    __attribute__((always_inline)) static void splat(Bytes8& out, u8 value) {
        __builtin_memset(&out, value, sizeof(Bytes8));
    }

    // A comparison of unsigned byte vectors yields -1 or 0 in signed byte
    // lanes; the conversion makes them 0xff or 0 in unsigned ones.
    __attribute__((always_inline)) static void equal(Bytes8& out, const Bytes8& a, const Bytes8& b) {
        out = __builtin_convertvector(a == b, Bytes8);
    }

    // One unsigned comparison per lane after subtracting `low` in wrapping
    // byte arithmetic: (x - low) mod 256 <= high - low, exact for low <= high.
    __attribute__((always_inline)) static void in_range(Bytes8& out, const Bytes8& x, u8 low, u8 high) {
        Bytes8 lows = {};
        splat(lows, low);
        Bytes8 limits = {};
        splat(limits, static_cast<u8>(high - low));
        Bytes8 offsets = x - lows;
        out = __builtin_convertvector(offsets <= limits, Bytes8);
    }

    __attribute__((always_inline)) static void bit_and(Bytes8& out, const Bytes8& a, const Bytes8& b) { out = a & b; }
    __attribute__((always_inline)) static void bit_or(Bytes8& out, const Bytes8& a, const Bytes8& b) { out = a | b; }
    __attribute__((always_inline)) static void bit_xor(Bytes8& out, const Bytes8& a, const Bytes8& b) { out = a ^ b; }
    // a & ~b.
    __attribute__((always_inline)) static void and_not(Bytes8& out, const Bytes8& a, const Bytes8& b) { out = a & ~b; }

    // One bit per lane (bit i for lane i) of a vector whose lanes are 0xff or
    // zero: each 64-bit word gathers its eight lanes (gather_byte_signs) into
    // the byte of the mask at 8 times its position.
    [[nodiscard]] __attribute__((always_inline)) static u64 mask(const Bytes8& lanes) {
        u64 lane_words[words] = {};
        __builtin_memcpy(lane_words, &lanes, sizeof(lane_words));
        u64 bits = 0;
        for (usize word = 0; word != words; ++word) {
            u64 gathered = gather_byte_signs(lane_words[word]);
            bits = bits | (gathered << (8 * word));
        }
        return bits;
    }
};

using Tier128 = TierVector<16>;
using Tier256 = TierVector<32>;

// ---- Kernel pieces -------------------------------------------------------

// Where a scan over whole vectors stopped. When `hits` is nonzero it holds
// one bit per lane of the vector at byte `offset`, and no lane before that
// vector matched; when zero, `offset` is the end of the scanned range and no
// lane before it matched.
struct ScanStop {
    usize offset;
    u64 hits;
};

// The length of the longest prefix of `count` bytes made of whole vectors of
// `width` bytes (a power of two).
[[nodiscard]] constexpr usize whole_end(usize count, usize width) {
    usize end = count - count % width;
    return end;
}

// The low `count` bits, count < 64: the lanes of a partial word.
[[nodiscard]] constexpr u64 low_lanes(usize count) {
    u64 lanes = (static_cast<u64>(1) << count) - 1;
    return lanes;
}

// The `count` bytes at `at`, 0 < count < 8, in the low lanes of a word whose
// other lanes are zero. Reads no byte beyond `count`.
__attribute__((always_inline)) inline void load_partial(u64& out, const u8* at, usize count) {
    out = 0;
    __builtin_memcpy(&out, at, count);
}

// ---- first_difference ----------------------------------------------------

// Scans the whole vectors of [offset, end) of `a` and `b` for a lane where
// they differ.
template <typename Tier>
[[nodiscard]] __attribute__((always_inline)) inline ScanStop first_difference_scan(const u8* a, const u8* b, usize offset, usize end) {
    u64 all_lanes = low_lanes(Tier::width);
    typename Tier::Bytes8 block_a = {};
    typename Tier::Bytes8 block_b = {};
    typename Tier::Bytes8 same = {};
    ScanStop stop = {offset, 0};
    while (stop.offset != end) {
        Tier::load(block_a, a + stop.offset);
        Tier::load(block_b, b + stop.offset);
        Tier::equal(same, block_a, block_b);
        stop.hits = all_lanes ^ Tier::mask(same);
        if (stop.hits != 0) {
            return stop;
        }
        stop.offset += Tier::width;
    }
    return stop;
}

// The lanes where the last `count` (< 8) bytes differ; zero when count is 0.
// The zero padding of both words is equal and is masked off as well.
[[nodiscard]] __attribute__((always_inline)) inline u64 first_difference_partial(const u8* a, const u8* b, usize count) {
    if (count == 0) {
        return 0;
    }
    u64 block_a = 0;
    u64 block_b = 0;
    load_partial(block_a, a, count);
    load_partial(block_b, b, count);
    u64 same = 0;
    TierScalar::equal(same, block_a, block_b);
    u64 hits = ~TierScalar::mask(same) & low_lanes(count);
    return hits;
}

// Index of the first byte where the `count` bytes at `a` and at `b` differ,
// or `count`. The ranges may overlap; neither is written. Whole vectors of
// `Tier`, then whole words of TierScalar, then the last count % 8 bytes as
// one partial word.
template <typename Tier>
[[nodiscard]] __attribute__((always_inline)) inline usize first_difference_kernel(const u8* a, const u8* b, usize count) {
    ScanStop vectors = first_difference_scan<Tier>(a, b, 0, whole_end(count, Tier::width));
    if (vectors.hits != 0) {
        usize index = vectors.offset + trailing_zeros(vectors.hits);
        return index;
    }
    ScanStop words = first_difference_scan<TierScalar>(a, b, vectors.offset, whole_end(count, TierScalar::width));
    if (words.hits != 0) {
        usize index = words.offset + trailing_zeros(words.hits);
        return index;
    }
    u64 tail = first_difference_partial(a + words.offset, b + words.offset, count - words.offset);
    if (tail == 0) {
        return count;
    }
    usize index = words.offset + trailing_zeros(tail);
    return index;
}

// ---- first_byte ----------------------------------------------------------

// Scans the whole vectors of [offset, end) of `bytes` for `value`.
template <typename Tier>
[[nodiscard]] __attribute__((always_inline)) inline ScanStop first_byte_scan(const u8* bytes, usize offset, usize end, u8 value) {
    typename Tier::Bytes8 pattern = {};
    Tier::splat(pattern, value);
    typename Tier::Bytes8 block = {};
    typename Tier::Bytes8 matches = {};
    ScanStop stop = {offset, 0};
    while (stop.offset != end) {
        Tier::load(block, bytes + stop.offset);
        Tier::equal(matches, block, pattern);
        stop.hits = Tier::mask(matches);
        if (stop.hits != 0) {
            return stop;
        }
        stop.offset += Tier::width;
    }
    return stop;
}

// The lanes of the last `count` (< 8) bytes equal to `value`; zero when
// count is 0. The zero padding would match a zero `value` and is masked off.
[[nodiscard]] __attribute__((always_inline)) inline u64 first_byte_partial(const u8* bytes, usize count, u8 value) {
    if (count == 0) {
        return 0;
    }
    u64 block = 0;
    load_partial(block, bytes, count);
    u64 pattern = 0;
    TierScalar::splat(pattern, value);
    u64 matches = 0;
    TierScalar::equal(matches, block, pattern);
    u64 hits = TierScalar::mask(matches) & low_lanes(count);
    return hits;
}

// Index of the first of the `count` bytes at `bytes` equal to `value`, or
// `count`. Stages as first_difference_kernel.
template <typename Tier>
[[nodiscard]] __attribute__((always_inline)) inline usize first_byte_kernel(const u8* bytes, usize count, u8 value) {
    ScanStop vectors = first_byte_scan<Tier>(bytes, 0, whole_end(count, Tier::width), value);
    if (vectors.hits != 0) {
        usize index = vectors.offset + trailing_zeros(vectors.hits);
        return index;
    }
    ScanStop words = first_byte_scan<TierScalar>(bytes, vectors.offset, whole_end(count, TierScalar::width), value);
    if (words.hits != 0) {
        usize index = words.offset + trailing_zeros(words.hits);
        return index;
    }
    u64 tail = first_byte_partial(bytes + words.offset, count - words.offset, value);
    if (tail == 0) {
        return count;
    }
    usize index = words.offset + trailing_zeros(tail);
    return index;
}

// ---- first_in_range ------------------------------------------------------

// Scans the whole vectors of [offset, end) of `bytes` for a byte in
// [low, high]; requires low <= high.
template <typename Tier>
[[nodiscard]] __attribute__((always_inline)) inline ScanStop first_in_range_scan(const u8* bytes, usize offset, usize end, u8 low, u8 high) {
    typename Tier::Bytes8 block = {};
    typename Tier::Bytes8 inside = {};
    ScanStop stop = {offset, 0};
    while (stop.offset != end) {
        Tier::load(block, bytes + stop.offset);
        Tier::in_range(inside, block, low, high);
        stop.hits = Tier::mask(inside);
        if (stop.hits != 0) {
            return stop;
        }
        stop.offset += Tier::width;
    }
    return stop;
}

// The lanes of the last `count` (< 8) bytes in [low, high]; zero when count
// is 0; requires low <= high. The zero padding would lie inside a range from
// 0 and is masked off.
[[nodiscard]] __attribute__((always_inline)) inline u64 first_in_range_partial(const u8* bytes, usize count, u8 low, u8 high) {
    if (count == 0) {
        return 0;
    }
    u64 block = 0;
    load_partial(block, bytes, count);
    u64 inside = 0;
    TierScalar::in_range(inside, block, low, high);
    u64 hits = TierScalar::mask(inside) & low_lanes(count);
    return hits;
}

// Index of the first of the `count` bytes at `bytes` with low <= byte <= high
// (unsigned), or `count`; low > high finds nothing. Stages as
// first_difference_kernel.
template <typename Tier>
[[nodiscard]] __attribute__((always_inline)) inline usize first_in_range_kernel(const u8* bytes, usize count, u8 low, u8 high) {
    if (low > high) {
        return count;
    }
    ScanStop vectors = first_in_range_scan<Tier>(bytes, 0, whole_end(count, Tier::width), low, high);
    if (vectors.hits != 0) {
        usize index = vectors.offset + trailing_zeros(vectors.hits);
        return index;
    }
    ScanStop words = first_in_range_scan<TierScalar>(bytes, vectors.offset, whole_end(count, TierScalar::width), low, high);
    if (words.hits != 0) {
        usize index = words.offset + trailing_zeros(words.hits);
        return index;
    }
    u64 tail = first_in_range_partial(bytes + words.offset, count - words.offset, low, high);
    if (tail == 0) {
        return count;
    }
    usize index = words.offset + trailing_zeros(tail);
    return index;
}

// ---- Block masks ---------------------------------------------------------

// The bytes of one mask block.
inline constexpr usize mask_block_bytes = 64;

// Bit i set when block[i] == value, for the 64 bytes at `block` (any
// alignment): 64 / width vectors, each mask shifted to its lanes' place.
template <typename Tier>
[[nodiscard]] __attribute__((always_inline)) inline u64 mask_equal_kernel(const u8* block, u8 value) {
    typename Tier::Bytes8 pattern = {};
    Tier::splat(pattern, value);
    typename Tier::Bytes8 part = {};
    typename Tier::Bytes8 matches = {};
    u64 bits = 0;
    for (usize offset = 0; offset != mask_block_bytes; offset += Tier::width) {
        Tier::load(part, block + offset);
        Tier::equal(matches, part, pattern);
        u64 part_bits = Tier::mask(matches);
        bits = bits | (part_bits << offset);
    }
    return bits;
}

// Bit i set when low <= block[i] <= high (unsigned), for the 64 bytes at
// `block`; zero when low > high.
template <typename Tier>
[[nodiscard]] __attribute__((always_inline)) inline u64 mask_in_range_kernel(const u8* block, u8 low, u8 high) {
    if (low > high) {
        return 0;
    }
    typename Tier::Bytes8 part = {};
    typename Tier::Bytes8 inside = {};
    u64 bits = 0;
    for (usize offset = 0; offset != mask_block_bytes; offset += Tier::width) {
        Tier::load(part, block + offset);
        Tier::in_range(inside, part, low, high);
        u64 part_bits = Tier::mask(inside);
        bits = bits | (part_bits << offset);
    }
    return bits;
}

} // namespace mir::core::simd
