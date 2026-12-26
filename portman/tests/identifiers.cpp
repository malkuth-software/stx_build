// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Standalone reference for every byte at every position and alignment.
// Compile once for native lanes and once with PORTMAN_TEST_SCALAR.
#include "identifier.hpp"

namespace {

using stxlib::u8;
using stxlib::u32;
using stxlib::usize;
using stxlib::portman::identifier_prefix;

constexpr usize width = stxlib::portman::Lanes16::width;
static_assert(width == 16);

[[nodiscard]] bool belongs(const u8 byte) noexcept {
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                "abcdefghijklmnopqrstuvwxyz"
                                "0123456789_";
    for (usize i = 0; i < sizeof(alphabet) - 1; ++i) {
        if (byte == static_cast<u8>(alphabet[i])) return true;
    }
    return false;
}

[[nodiscard]] bool check_bytes() noexcept {
    // At the final alignment the last byte is the last readable byte.
    alignas(16) char storage[width * 2 - 1]{};
    for (char& byte : storage) byte = 'm';
    for (usize offset = 0; offset < width; ++offset) {
        char* const block = storage + offset;
        for (usize index = 0; index < width; ++index) {
            for (u32 value = 0; value < 256; ++value) {
                const u8 byte = static_cast<u8>(value);
                __builtin_memcpy(block + index, &byte, sizeof(byte));
                const usize expected = belongs(byte) ? width : index;
                const u32 actual = identifier_prefix(block);
                if (actual != expected) return false;
            }
            block[index] = 'm';
        }
    }
    return true;
}

[[nodiscard]] bool check_masks() noexcept {
    // Every subset of the sixteen lanes can end the run. Verify first-match
    // reduction independently of the single offending byte cases above.
    constexpr u32 limit = 1U << width;
    for (u32 mask = 0; mask < limit; ++mask) {
        char block[width]{};
        usize expected = width;
        for (usize index = 0; index < width; ++index) {
            const bool stop = (mask & (1U << index)) != 0;
            block[index] = stop ? '$' : '_';
            if (stop && expected == width) expected = index;
        }
        const u32 actual = identifier_prefix(block);
        if (actual != expected) return false;
    }
    return true;
}

} // namespace

int main() {
    if (!check_bytes()) return 1;
    if (!check_masks()) return 2;
    return 0;
}
