// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#pragma once

// The two private scanners share baseline lanes with the conventions of STXlib's
// R12 byte scan. No CPU probe or module state is needed. This header also enters
// Clang's C++17 lexer. Each load borrows exactly 16 readable bytes for the call.
// Comparisons produce 0xff or 0x00 per byte. mask and first_unset take only
// comparison values. Bit zero belongs to the byte at the lowest address.
#include "stxlib/types.hpp"

#if !defined(PORTMAN_TEST_SCALAR) && (defined(__aarch64__) || defined(_M_ARM64))
#include <arm_neon.h>
#elif !defined(PORTMAN_TEST_SCALAR) && (defined(__x86_64__) || defined(_M_X64))
#include <emmintrin.h>
#endif

namespace stxlib::portman {

struct Lanes16 final {
    static constexpr usize width = 16;

#if !defined(PORTMAN_TEST_SCALAR) && (defined(__aarch64__) || defined(_M_ARM64))
    using Value = uint8x16_t;

    [[nodiscard]] static inline Value splat(const u8 byte) noexcept {
        const Value result = vdupq_n_u8(byte);
        return result;
    }

    [[nodiscard]] static inline Value equal(const Value a, const Value b) noexcept {
        const Value result = vceqq_u8(a, b);
        return result;
    }

    // Inclusive, with low <= high. Unsigned lane subtraction wraps below low.
    [[nodiscard]] static inline Value in_range(const Value bytes, const u8 low, const u8 high) noexcept {
        const Value distance = vsubq_u8(bytes, splat(low));
        const Value limit = splat(static_cast<u8>(high - low));
        const Value result = vcleq_u8(distance, limit);
        return result;
    }

    [[nodiscard]] static inline Value either(const Value a, const Value b) noexcept {
        const Value result = vorrq_u8(a, b);
        return result;
    }

    [[nodiscard]] static inline u32 mask(const Value comparison) noexcept {
        // Three pairwise reductions leave one independent sum per half.
        const Value weights = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
        const Value bits = vandq_u8(comparison, weights);
        const Value pairs = vpaddq_u8(bits, bits);
        const Value groups = vpaddq_u8(pairs, pairs);
        const Value halves = vpaddq_u8(groups, groups);
        const u32 low = vgetq_lane_u8(halves, 0);
        const u32 high = vgetq_lane_u8(halves, 1);
        const u32 result = low | (high << 8U);
        return result;
    }

    [[nodiscard]] static inline u32 first_unset(const Value comparison) noexcept {
        const Value positions = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
        const Value candidates = vbslq_u8(comparison, splat(16), positions);
        const u32 result = vminvq_u8(candidates);
        return result;
    }

#elif !defined(PORTMAN_TEST_SCALAR) && (defined(__x86_64__) || defined(_M_X64))
    using Value = __m128i;

    [[nodiscard]] static inline Value splat(const u8 byte) noexcept {
        const Value result = _mm_set1_epi8(static_cast<char>(byte));
        return result;
    }

    [[nodiscard]] static inline Value equal(const Value a, const Value b) noexcept {
        const Value result = _mm_cmpeq_epi8(a, b);
        return result;
    }

    // Inclusive, with low <= high. SSE2 supplies unsigned byte minimum.
    [[nodiscard]] static inline Value in_range(const Value bytes, const u8 low, const u8 high) noexcept {
        const Value distance = _mm_sub_epi8(bytes, splat(low));
        const Value limit = splat(static_cast<u8>(high - low));
        const Value bounded = _mm_min_epu8(distance, limit);
        const Value result = equal(distance, bounded);
        return result;
    }

    [[nodiscard]] static inline Value either(const Value a, const Value b) noexcept {
        const Value result = _mm_or_si128(a, b);
        return result;
    }

    [[nodiscard]] static inline u32 mask(const Value comparison) noexcept {
        const u32 result = static_cast<u32>(_mm_movemask_epi8(comparison));
        return result;
    }

#else
    struct Value final {
        u8 bytes[width];
    };

    [[nodiscard]] static inline Value splat(const u8 byte) noexcept {
        Value result{};
        for (usize i = 0; i < width; ++i) result.bytes[i] = byte;
        return result;
    }

    [[nodiscard]] static inline Value equal(const Value a, const Value b) noexcept {
        Value result{};
        for (usize i = 0; i < width; ++i) {
            const bool match = a.bytes[i] == b.bytes[i];
            result.bytes[i] = static_cast<u8>(255U * static_cast<u32>(match));
        }
        return result;
    }

    [[nodiscard]] static inline Value in_range(const Value bytes, const u8 low, const u8 high) noexcept {
        Value result{};
        for (usize i = 0; i < width; ++i) {
            const u32 above = static_cast<u32>(low <= bytes.bytes[i]);
            const u32 below = static_cast<u32>(bytes.bytes[i] <= high);
            result.bytes[i] = static_cast<u8>(255U * (above & below));
        }
        return result;
    }

    [[nodiscard]] static inline Value either(const Value a, const Value b) noexcept {
        Value result{};
        for (usize i = 0; i < width; ++i) result.bytes[i] = static_cast<u8>(a.bytes[i] | b.bytes[i]);
        return result;
    }

    [[nodiscard]] static inline u32 mask(const Value comparison) noexcept {
        u32 result = 0;
        for (usize i = 0; i < width; ++i) {
            const u32 bit = comparison.bytes[i] >> 7U;
            result |= bit << i;
        }
        return result;
    }
#endif

#if defined(PORTMAN_TEST_SCALAR) || (!defined(__aarch64__) && !defined(_M_ARM64))
    [[nodiscard]] static inline u32 first_unset(const Value comparison) noexcept {
        // The bit at position 16 terminates even an all-matching group.
        const u32 candidates = mask(comparison) ^ 0x1ffffU;
        const u32 result = static_cast<u32>(__builtin_ctz(candidates));
        return result;
    }
#endif

    [[nodiscard]] static inline Value load(const char* const bytes) noexcept {
        static_assert(sizeof(Value) == width);
        Value result{};
        __builtin_memcpy(&result, bytes, width);
        return result;
    }
};

} // namespace stxlib::portman
