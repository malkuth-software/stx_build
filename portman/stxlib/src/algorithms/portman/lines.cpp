// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "portman_lines.h"

#include "lanes.hpp"

#include <bit>

namespace stxlib::portman {
namespace {

constexpr u32 block_bytes = 64;
static_assert(4 * Lanes16::width == block_bytes);

struct Separators final {
    u64 cr;
    u64 lf;
};

// The caller provides one full block and its successor byte. Every load is
// unaligned. Bit i denotes the end of a physical line at byte i.
[[nodiscard]] inline u64 line_ends(const char* const bytes) noexcept {
    const Lanes16::Value cr = Lanes16::splat('\r');
    const Lanes16::Value lf = Lanes16::splat('\n');
    Separators found{};
    for (usize offset = 0; offset < block_bytes; offset += Lanes16::width) {
        const Lanes16::Value group = Lanes16::load(bytes + offset);
        const Lanes16::Value is_cr = Lanes16::equal(group, cr);
        const Lanes16::Value is_lf = Lanes16::equal(group, lf);
        const u64 cr_bits = Lanes16::mask(is_cr);
        const u64 lf_bits = Lanes16::mask(is_lf);
        found.cr |= cr_bits << offset;
        found.lf |= lf_bits << offset;
    }
    const u64 successor = static_cast<u64>(bytes[block_bytes] == '\n');
    const u64 followed_by_lf = (found.lf >> 1U) | (successor << 63U);
    const u64 ends = found.lf | (found.cr & ~followed_by_lf);
    return ends;
}

// Only called with events present. Offset is the absolute position of the
// block's first byte. Only live bytes can set a bit, including in a padded tail.
[[nodiscard]] inline u32 take_end(u64& events, const u32 offset) noexcept {
    const u32 position = static_cast<u32>(std::countr_zero(events));
    events &= events - 1U;
    const u32 end = offset + position + 1U;
    return end;
}

// Compute the available prefix once, including in the final partial block.
[[nodiscard]] inline u32 emit_prefix(u64 events, const u32 offset, u32* const output, const u32 slots) noexcept {
    const u32 count = static_cast<u32>(std::popcount(events));
    const u32 limit = count < slots ? count : slots;
    for (u32 i = 0; i < limit; ++i) {
        const u32 end = take_end(events, offset);
        output[i] = end;
    }
    return limit;
}

[[nodiscard]] PortmanLineBatch scan(const char* const input, const u32 length, const u32 start,
                                    u32* const output, const u32 capacity) noexcept {
    u32 offset = start;
    u32 written = 0;

    // With more than one block of slots available even a run of LFs fits.
    while (length - offset > block_bytes && capacity - written > block_bytes) {
        u64 events = line_ends(input + offset);
        while (events != 0) {
            const u32 end = take_end(events, offset);
            output[written] = end;
            ++written;
        }
        offset += block_bytes;
    }

    // At most 64 slots remain here if there are complete interior blocks left.
    // A sparse file can still have many such blocks. Only actual events cost
    // a slot, and the last slot consumes no part of the following line.
    while (length - offset > block_bytes) {
        const u64 events = line_ends(input + offset);
        const u32 added = emit_prefix(events, offset, output + written, capacity - written);
        written += added;
        if (written == capacity) {
            const u32 end = output[written - 1U];
            return PortmanLineBatch{end - start, written};
        }
        offset += block_bytes;
    }

    // A non-LF guard after the real extent makes a terminal CR an event.
    // Padding never contributes a bit. No read from input[length] is needed.
    char tail[block_bytes + 1U]{};
    const u32 remaining = length - offset;
    __builtin_memcpy(tail, input + offset, remaining);
    const u64 events = line_ends(tail);
    const u32 added = emit_prefix(events, offset, output + written, capacity - written);
    written += added;
    const u32 end = written == capacity ? output[written - 1U] : length;
    return PortmanLineBatch{end - start, written};
}

} // namespace
} // namespace stxlib::portman

extern "C" PortmanLineBatch portman_line_batch(const char* const input, const uint32_t length,
                                                const uint32_t start, uint32_t* const output,
                                                const uint32_t capacity) noexcept {
    if (start >= length || capacity == 0 || input == nullptr || output == nullptr) {
        return PortmanLineBatch{0, 0};
    }
    const PortmanLineBatch result = stxlib::portman::scan(input, length, start, output, capacity);
    return result;
}
