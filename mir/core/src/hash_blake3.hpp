#pragma once

// MIR.Core module 7, `hash`: the BLAKE3 compression, transcribed from the
// specification (O'Connor, Aumasson, Neves and Wilcox-O'Hearn, "BLAKE3: one
// function, fast everywhere", 2020) and its reference_impl.rs
// (github.com/BLAKE3-team/BLAKE3), written once as kernel templates over the
// tiers of simd_tiers.hpp. Private to src/hash.cpp and src/hash_avx2.cpp,
// which instantiate it; nothing outside them includes it.
//
// A tier of `lanes` 32-bit lanes (1 for TierScalar, 4 for Tier128, 8 for
// Tier256) compresses `lanes` independent nodes at once, one node per lane,
// in the transposed layout: vector i of the state holds word i of every
// lane's state. Blocks are loaded per lane and transposed by
// __builtin_shufflevector; chaining values are transposed back on store.
// Every word is little-endian in memory, which both MIR architectures load
// natively (simd_tiers.hpp asserts it). As in simd_tiers.hpp, vectors are
// passed by reference or through arrays, never by value.

#include "mir/core/base.hpp"
#include "mir/core/hash.hpp"
#include "mir/core/simd_tiers.hpp"

namespace mir::core::blake3 {

// ---- Constants (reference_impl.rs) ---------------------------------------

inline constexpr u32 iv[8] = {
    0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19,
};

inline constexpr u8 message_permutation[16] = {2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8};

inline constexpr u32 chunk_start = 1;
inline constexpr u32 chunk_end = 2;
inline constexpr u32 parent = 4;
inline constexpr u32 root = 8;

inline constexpr usize rounds = 7;
inline constexpr usize blocks_per_chunk = hash_chunk_bytes / hash_block_bytes;

// The message word each round reads at each position: round 0 reads the
// block in order, and round r reads round r - 1's words permuted, so
// schedule[r][i] = schedule[r - 1][message_permutation[i]] (the reference's
// permute between rounds, folded into indices).
struct MessageSchedule {
    u8 index[rounds][16];
};

[[nodiscard]] constexpr MessageSchedule make_message_schedule() {
    MessageSchedule schedule = {};
    for (usize i = 0; i != 16; ++i) {
        schedule.index[0][i] = static_cast<u8>(i);
    }
    for (usize r = 1; r != rounds; ++r) {
        for (usize i = 0; i != 16; ++i) {
            schedule.index[r][i] = schedule.index[r - 1][message_permutation[i]];
        }
    }
    return schedule;
}

inline constexpr MessageSchedule message_schedule = make_message_schedule();

// The eight words of a chaining value, word i at index i.
struct ChainingValue {
    u32 words[8];
};

// ---- Lane-parallel compression -------------------------------------------

// The 32-bit lanes of a tier's word vector.
template <typename Tier>
[[nodiscard]] constexpr usize lanes_of() {
    usize lanes = sizeof(typename Tier::Words32) / sizeof(u32);
    return lanes;
}

template <typename Tier>
__attribute__((always_inline)) inline void splat_words(typename Tier::Words32& out, u32 value) {
    constexpr usize lanes = lanes_of<Tier>();
    u32 values[lanes] = {};
    for (usize lane = 0; lane != lanes; ++lane) {
        values[lane] = value;
    }
    __builtin_memcpy(&out, values, sizeof(out));
}

// Rotation right by n of every 32-bit lane, as a shift pair.
template <u32 n, typename Words>
__attribute__((always_inline)) inline void rotate_right(Words& x) {
    x = (x >> n) | (x << (32 - n));
}

// The quarter-round G of the specification on four state words and two
// message words, lane-parallel.
template <typename Words>
__attribute__((always_inline)) inline void mix(Words& a, Words& b, Words& c, Words& d, const Words& x, const Words& y) {
    a = a + b + x;
    d = d ^ a;
    rotate_right<16>(d);
    c = c + d;
    b = b ^ c;
    rotate_right<12>(b);
    a = a + b + y;
    d = d ^ a;
    rotate_right<8>(d);
    c = c + d;
    b = b ^ c;
    rotate_right<7>(b);
}

// Round r: the columns, then the diagonals, of the 4x4 state.
template <usize r, typename Words>
__attribute__((always_inline)) inline void round(Words* v, const Words* m) {
    mix(v[0], v[4], v[8], v[12], m[message_schedule.index[r][0]], m[message_schedule.index[r][1]]);
    mix(v[1], v[5], v[9], v[13], m[message_schedule.index[r][2]], m[message_schedule.index[r][3]]);
    mix(v[2], v[6], v[10], v[14], m[message_schedule.index[r][4]], m[message_schedule.index[r][5]]);
    mix(v[3], v[7], v[11], v[15], m[message_schedule.index[r][6]], m[message_schedule.index[r][7]]);
    mix(v[0], v[5], v[10], v[15], m[message_schedule.index[r][8]], m[message_schedule.index[r][9]]);
    mix(v[1], v[6], v[11], v[12], m[message_schedule.index[r][10]], m[message_schedule.index[r][11]]);
    mix(v[2], v[7], v[8], v[13], m[message_schedule.index[r][12]], m[message_schedule.index[r][13]]);
    mix(v[3], v[4], v[9], v[14], m[message_schedule.index[r][14]], m[message_schedule.index[r][15]]);
}

// The compression function on `lanes` nodes: `cv` (8 vectors) is the input
// chaining value and receives the first eight output words,
// v[i] ^ v[i + 8]; `m` (16 vectors) is the message; the counter's low and
// high words are per lane; the block length and flags are common to all
// lanes. The last eight output words (the extended output) are not
// computed: MIR uses 32 bytes.
template <typename Tier>
__attribute__((always_inline)) inline void compress_lanes(typename Tier::Words32* cv, const typename Tier::Words32* m, const typename Tier::Words32& counter_low, const typename Tier::Words32& counter_high, u32 block_length, u32 flags) {
    using Words = typename Tier::Words32;
    Words v[16] = {};
    for (usize i = 0; i != 8; ++i) {
        v[i] = cv[i];
    }
    for (usize i = 0; i != 4; ++i) {
        splat_words<Tier>(v[8 + i], iv[i]);
    }
    v[12] = counter_low;
    v[13] = counter_high;
    splat_words<Tier>(v[14], block_length);
    splat_words<Tier>(v[15], flags);
    round<0>(v, m);
    round<1>(v, m);
    round<2>(v, m);
    round<3>(v, m);
    round<4>(v, m);
    round<5>(v, m);
    round<6>(v, m);
    for (usize i = 0; i != 8; ++i) {
        cv[i] = v[i] ^ v[i + 8];
    }
}

// ---- Transposition -------------------------------------------------------

// out[t] lane j = rows[j] lane t, for the lanes x lanes matrix of words in
// `rows` (lanes vectors). An involution, so it also transposes back. `out`
// and `rows` must not overlap.
template <typename Tier>
__attribute__((always_inline)) inline void transpose(typename Tier::Words32* out, const typename Tier::Words32* rows) {
    using Words = typename Tier::Words32;
    constexpr usize lanes = lanes_of<Tier>();
    if constexpr (lanes == 1) {
        out[0] = rows[0];
    } else if constexpr (lanes == 4) {
        // Interleave the words of row pairs, then pairs of words.
        Words ab_low = __builtin_shufflevector(rows[0], rows[1], 0, 4, 1, 5);
        Words ab_high = __builtin_shufflevector(rows[0], rows[1], 2, 6, 3, 7);
        Words cd_low = __builtin_shufflevector(rows[2], rows[3], 0, 4, 1, 5);
        Words cd_high = __builtin_shufflevector(rows[2], rows[3], 2, 6, 3, 7);
        out[0] = __builtin_shufflevector(ab_low, cd_low, 0, 1, 4, 5);
        out[1] = __builtin_shufflevector(ab_low, cd_low, 2, 3, 6, 7);
        out[2] = __builtin_shufflevector(ab_high, cd_high, 0, 1, 4, 5);
        out[3] = __builtin_shufflevector(ab_high, cd_high, 2, 3, 6, 7);
    } else {
        static_assert(lanes == 8, "the tiers have 1, 4 or 8 lanes");
        // Stage 1: the words of row pairs (2g, 2g + 1); low_g holds columns
        // 0..3 as pairs, high_g columns 4..7.
        Words low_0 = __builtin_shufflevector(rows[0], rows[1], 0, 8, 1, 9, 2, 10, 3, 11);
        Words high_0 = __builtin_shufflevector(rows[0], rows[1], 4, 12, 5, 13, 6, 14, 7, 15);
        Words low_1 = __builtin_shufflevector(rows[2], rows[3], 0, 8, 1, 9, 2, 10, 3, 11);
        Words high_1 = __builtin_shufflevector(rows[2], rows[3], 4, 12, 5, 13, 6, 14, 7, 15);
        Words low_2 = __builtin_shufflevector(rows[4], rows[5], 0, 8, 1, 9, 2, 10, 3, 11);
        Words high_2 = __builtin_shufflevector(rows[4], rows[5], 4, 12, 5, 13, 6, 14, 7, 15);
        Words low_3 = __builtin_shufflevector(rows[6], rows[7], 0, 8, 1, 9, 2, 10, 3, 11);
        Words high_3 = __builtin_shufflevector(rows[6], rows[7], 4, 12, 5, 13, 6, 14, 7, 15);
        // Stage 2: pairs of pairs, rows 0..3 (suffix _0) and rows 4..7
        // (suffix _1), two columns per vector: c01 holds columns 0 and 1.
        Words c01_0 = __builtin_shufflevector(low_0, low_1, 0, 1, 8, 9, 2, 3, 10, 11);
        Words c23_0 = __builtin_shufflevector(low_0, low_1, 4, 5, 12, 13, 6, 7, 14, 15);
        Words c45_0 = __builtin_shufflevector(high_0, high_1, 0, 1, 8, 9, 2, 3, 10, 11);
        Words c67_0 = __builtin_shufflevector(high_0, high_1, 4, 5, 12, 13, 6, 7, 14, 15);
        Words c01_1 = __builtin_shufflevector(low_2, low_3, 0, 1, 8, 9, 2, 3, 10, 11);
        Words c23_1 = __builtin_shufflevector(low_2, low_3, 4, 5, 12, 13, 6, 7, 14, 15);
        Words c45_1 = __builtin_shufflevector(high_2, high_3, 0, 1, 8, 9, 2, 3, 10, 11);
        Words c67_1 = __builtin_shufflevector(high_2, high_3, 4, 5, 12, 13, 6, 7, 14, 15);
        // Stage 3: rows 0..3, then rows 4..7, of one column.
        out[0] = __builtin_shufflevector(c01_0, c01_1, 0, 1, 2, 3, 8, 9, 10, 11);
        out[1] = __builtin_shufflevector(c01_0, c01_1, 4, 5, 6, 7, 12, 13, 14, 15);
        out[2] = __builtin_shufflevector(c23_0, c23_1, 0, 1, 2, 3, 8, 9, 10, 11);
        out[3] = __builtin_shufflevector(c23_0, c23_1, 4, 5, 6, 7, 12, 13, 14, 15);
        out[4] = __builtin_shufflevector(c45_0, c45_1, 0, 1, 2, 3, 8, 9, 10, 11);
        out[5] = __builtin_shufflevector(c45_0, c45_1, 4, 5, 6, 7, 12, 13, 14, 15);
        out[6] = __builtin_shufflevector(c67_0, c67_1, 0, 1, 2, 3, 8, 9, 10, 11);
        out[7] = __builtin_shufflevector(c67_0, c67_1, 4, 5, 6, 7, 12, 13, 14, 15);
    }
}

// The 16 message vectors of `lanes` blocks of 64 bytes, lane j's block at
// first + j * lane_stride: the words in groups of `lanes`, each group loaded
// per lane and transposed.
template <typename Tier>
__attribute__((always_inline)) inline void load_messages(typename Tier::Words32* m, const u8* first, usize lane_stride) {
    using Words = typename Tier::Words32;
    constexpr usize lanes = lanes_of<Tier>();
    Words rows[lanes] = {};
    for (usize group = 0; group != 16 / lanes; ++group) {
        for (usize lane = 0; lane != lanes; ++lane) {
            const u8* at = first + lane * lane_stride + group * sizeof(Words);
            __builtin_memcpy(&rows[lane], at, sizeof(Words));
        }
        transpose<Tier>(m + group * lanes, rows);
    }
}

// Stores the chaining value of lane j (its word i in cv[i]) to out[j].
template <typename Tier>
__attribute__((always_inline)) inline void store_chaining_values(ChainingValue* out, const typename Tier::Words32* cv) {
    using Words = typename Tier::Words32;
    constexpr usize lanes = lanes_of<Tier>();
    Words rows[lanes] = {};
    for (usize group = 0; group != 8 / lanes; ++group) {
        transpose<Tier>(rows, cv + group * lanes);
        for (usize lane = 0; lane != lanes; ++lane) {
            __builtin_memcpy(out[lane].words + group * lanes, &rows[lane], sizeof(Words));
        }
    }
}

// ---- Kernels -------------------------------------------------------------

// The chaining values of `lanes` consecutive whole chunks at `input`
// (lanes x 1024 bytes, all read), the first with chunk counter `counter`,
// into out[0 .. lanes). None of them is the root.
template <typename Tier>
__attribute__((always_inline)) inline void hash_chunks_kernel(const u8* input, u64 counter, ChainingValue* out) {
    using Words = typename Tier::Words32;
    constexpr usize lanes = lanes_of<Tier>();
    Words cv[8] = {};
    for (usize i = 0; i != 8; ++i) {
        splat_words<Tier>(cv[i], iv[i]);
    }
    u32 lows[lanes] = {};
    u32 highs[lanes] = {};
    for (usize lane = 0; lane != lanes; ++lane) {
        u64 lane_counter = counter + lane;
        lows[lane] = static_cast<u32>(lane_counter);
        highs[lane] = static_cast<u32>(lane_counter >> 32);
    }
    Words counter_low = {};
    Words counter_high = {};
    __builtin_memcpy(&counter_low, lows, sizeof(Words));
    __builtin_memcpy(&counter_high, highs, sizeof(Words));
    Words m[16] = {};
    u32 block_length = static_cast<u32>(hash_block_bytes);
    // The first block carries CHUNK_START, the last CHUNK_END, the fourteen
    // between no flag.
    load_messages<Tier>(m, input, hash_chunk_bytes);
    compress_lanes<Tier>(cv, m, counter_low, counter_high, block_length, chunk_start);
    for (usize block = 1; block != blocks_per_chunk - 1; ++block) {
        load_messages<Tier>(m, input + block * hash_block_bytes, hash_chunk_bytes);
        compress_lanes<Tier>(cv, m, counter_low, counter_high, block_length, 0);
    }
    load_messages<Tier>(m, input + (blocks_per_chunk - 1) * hash_block_bytes, hash_chunk_bytes);
    compress_lanes<Tier>(cv, m, counter_low, counter_high, block_length, chunk_end);
    store_chaining_values<Tier>(out, cv);
}

// The chaining values of `lanes` parent nodes, parent j of children[2j] and
// children[2j + 1], into out[0 .. lanes). None of them is the root. Every
// child is loaded before any output is stored, so `out` may be `children`:
// a subtree is reduced in place.
template <typename Tier>
__attribute__((always_inline)) inline void hash_parents_kernel(const ChainingValue* children, ChainingValue* out) {
    using Words = typename Tier::Words32;
    Words cv[8] = {};
    for (usize i = 0; i != 8; ++i) {
        splat_words<Tier>(cv[i], iv[i]);
    }
    Words zero = {};
    Words m[16] = {};
    const u8* first = reinterpret_cast<const u8*>(children);
    load_messages<Tier>(m, first, 2 * sizeof(ChainingValue));
    compress_lanes<Tier>(cv, m, zero, zero, static_cast<u32>(hash_block_bytes), parent);
    store_chaining_values<Tier>(out, cv);
}

} // namespace mir::core::blake3
