// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#pragma once

#include "lanes.hpp"

namespace stxlib::portman {

// Borrow exactly sixteen readable bytes for this call. Return the length of
// the initial run of [A-Za-z0-9_]. The lexer handles extensions and escapes.
[[nodiscard]] static inline u32 identifier_prefix(const char* const bytes) noexcept {
    const Lanes16::Value input = Lanes16::load(bytes);
    const Lanes16::Value lower_bit = Lanes16::splat(0x20U);
    const Lanes16::Value lower = Lanes16::either(input, lower_bit);
    const Lanes16::Value letters = Lanes16::in_range(lower, 'a', 'z');
    const Lanes16::Value digits = Lanes16::in_range(input, '0', '9');
    const Lanes16::Value underline = Lanes16::splat('_');
    const Lanes16::Value underscores = Lanes16::equal(input, underline);
    const Lanes16::Value alphanumeric = Lanes16::either(letters, digits);
    const Lanes16::Value valid = Lanes16::either(alphanumeric, underscores);
    const u32 length = Lanes16::first_unset(valid);
    return length;
}

} // namespace stxlib::portman
