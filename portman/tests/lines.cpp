// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "lanes.hpp"
#include "portman_lines.h"

#include <cstdio>

namespace {

using stxlib::u8;
using stxlib::u32;
using stxlib::u64;
using stxlib::usize;
using stxlib::portman::Lanes16;

constexpr u32 largest_batch = 4096;
constexpr u32 longest = 2 * largest_batch + 16;
constexpr u32 sentinel = 0xab12cdefU;

// A single-threaded test owns and reuses both arrays. The input is a separate
// object so ASan can catch a vector read beyond even the last byte of a tail.
struct TestRoom final {
    u32 slots[largest_batch + 2U];
    u64 calls;
    u64 cases;
};

[[nodiscard]] bool masks() noexcept {
    char bytes[Lanes16::width]{};
    const Lanes16::Value needle = Lanes16::splat('X');
    for (u32 pattern = 0; pattern < 65536U; ++pattern) {
        u32 first = 16;
        for (u32 i = 0; i < 16; ++i) {
            const bool set = (pattern & (1U << i)) != 0;
            bytes[i] = set ? 'X' : 'Y';
            if (!set && first == 16) first = i;
        }
        const Lanes16::Value group = Lanes16::load(bytes);
        const Lanes16::Value comparison = Lanes16::equal(group, needle);
        if (Lanes16::mask(comparison) != pattern) return false;
        if (Lanes16::first_unset(comparison) != first) return false;
    }
    return true;
}

[[nodiscard]] bool ranges() noexcept {
    char bytes[Lanes16::width]{};
    for (u32 beginning = 0; beginning < 256; beginning += 16) {
        for (u32 i = 0; i < 16; ++i) bytes[i] = static_cast<char>(beginning + i);
        const Lanes16::Value group = Lanes16::load(bytes);
        for (u32 low = 0; low < 256; ++low) {
            for (u32 high = low; high < 256; ++high) {
                u32 expected = 0;
                for (u32 i = 0; i < 16; ++i) {
                    const u32 byte = beginning + i;
                    if (low <= byte && byte <= high) expected |= 1U << i;
                }
                const Lanes16::Value hits = Lanes16::in_range(group, static_cast<u8>(low), static_cast<u8>(high));
                if (Lanes16::mask(hits) != expected) return false;
            }
        }
        const Lanes16::Value lower = Lanes16::either(group, Lanes16::splat(0x20));
        for (u32 i = 0; i < 16; ++i) {
            const u8 folded = static_cast<u8>((beginning + i) | 0x20U);
            const Lanes16::Value hits = Lanes16::equal(lower, Lanes16::splat(folded));
            if (Lanes16::mask(hits) != (1U << i)) return false;
        }
    }
    return true;
}

[[nodiscard]] bool no_progress(const PortmanLineBatch batch) noexcept {
    return batch.consumed == 0 && batch.written == 0;
}

[[nodiscard]] bool refusals() noexcept {
    u32 slot = sentinel;
    if (!no_progress(portman_line_batch(nullptr, 0, 0, nullptr, 0))) return false;
    if (!no_progress(portman_line_batch(nullptr, 1, 0, &slot, 1))) return false;
    if (!no_progress(portman_line_batch("\r", 1, 0, nullptr, 1))) return false;
    if (!no_progress(portman_line_batch("\r", 1, 1, &slot, 1))) return false;
    if (!no_progress(portman_line_batch("\r", 1, 2, &slot, 1))) return false;
    if (!no_progress(portman_line_batch("\r", 1, UINT32_MAX, &slot, 1))) return false;
    if (!no_progress(portman_line_batch("\r", 1, 0, &slot, 0))) return false;
    return slot == sentinel;
}

// Read one byte at a time and skip the second byte of CRLF. This oracle has
// no masks, artificial padding or SIMD group boundaries in common with scan.
[[nodiscard]] bool compare(TestRoom& room, const char* const input, const u32 length,
                           const u32 capacity, const u32 initial = 0) noexcept {
    if (capacity == 0 || capacity > largest_batch || initial > length) return false;
    ++room.cases;
    u32 start = initial;
    do {
        for (u32 i = 0; i < capacity + 2U; ++i) room.slots[i] = sentinel;
        ++room.calls;
        const PortmanLineBatch actual = portman_line_batch(input, length, start, room.slots + 1, capacity);
        u32 offset = start;
        u32 written = 0;
        while (offset < length && written < capacity) {
            const char byte = input[offset];
            ++offset;
            if (byte == '\r') {
                if (offset < length && input[offset] == '\n') ++offset;
            } else if (byte != '\n') {
                continue;
            }
            ++written;
            if (room.slots[written] != offset) return false;
        }
        if (actual.consumed != offset - start || actual.written != written) return false;
        if (room.slots[0] != sentinel) return false;
        for (u32 i = written + 1U; i < capacity + 2U; ++i) {
            if (room.slots[i] != sentinel) return false;
        }
        start = offset;
    } while (start < length);
    return true;
}

[[nodiscard]] bool short_inputs(TestRoom& room, char* const storage) noexcept {
    constexpr char alphabet[4] = {'\r', '\n', '\0', 'x'};
    for (u32 length = 0; length <= 7; ++length) {
        char* const input = storage + (longest - length);
        const u32 cases = 1U << (2U * length);
        for (u32 sample = 0; sample < cases; ++sample) {
            u32 encoding = sample;
            for (u32 i = 0; i < length; ++i) {
                input[i] = alphabet[encoding & 3U];
                encoding >>= 2U;
            }
            for (u32 capacity = 1; capacity <= length + 1U; ++capacity) {
                if (!compare(room, input, length, capacity)) return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool boundaries(TestRoom& room, char* const storage) noexcept {
    constexpr char cycle[] = {'\0', '\v', '\f', 14, '\t', 'A', static_cast<char>(255)};
    constexpr u32 capacities[] = {1, 2, 3, 63, 64, 65, 255};
    for (u32 length = 1; length <= 196; ++length) {
        char* const input = storage + (longest - length);
        for (u32 i = 0; i < length; ++i) input[i] = cycle[i % sizeof(cycle)];
        for (u32 capacity : capacities) {
            if (!compare(room, input, length, capacity)) return false;
        }
        for (u32 cut = 0; cut < length; ++cut) {
            input[cut] = '\r';
            if (cut + 1U < length) input[cut + 1U] = '\n';
            if (cut + 2U < length) input[cut + 2U] = '\r';
            for (u32 capacity : capacities) {
                if (!compare(room, input, length, capacity)) return false;
            }
            if (!compare(room, input, length, 1, cut)) return false;
            if (!compare(room, input, length, 2, cut + 1U)) return false;
            for (u32 i = cut; i < length && i < cut + 3U; ++i) input[i] = cycle[i % sizeof(cycle)];
        }
    }
    return true;
}

[[nodiscard]] bool batches(TestRoom& room, char* const input) noexcept {
    constexpr char kinds[] = {'\r', '\n', 'A'};
    constexpr u32 large[] = {257, 511, 512, 513, 4095, 4096};
    for (char byte : kinds) {
        for (u32 i = 0; i < longest; ++i) input[i] = byte;
        for (u32 capacity = 1; capacity <= 256; ++capacity) {
            if (!compare(room, input, longest, capacity)) return false;
        }
        for (u32 capacity : large) {
            if (!compare(room, input, longest, capacity)) return false;
        }
    }

    // Mixed runs rotate the origin of each batch through all lane positions.
    for (u32 i = 0; i < longest; ++i) {
        const u32 selector = (i * 17U + i / 13U) % 5U;
        input[i] = kinds[selector % 3U];
    }
    for (u32 capacity = 1; capacity <= 256; ++capacity) {
        if (!compare(room, input, longest, capacity)) return false;
    }
    for (u32 capacity : large) {
        if (!compare(room, input, longest, capacity)) return false;
    }
    return true;
}

} // namespace

int main() {
    static TestRoom room{};
    alignas(16) static char input[longest]{};
    if (!masks()) return 1;
    if (!ranges()) return 2;
    if (!refusals()) return 3;
    if (!short_inputs(room, input)) return 4;
    if (!boundaries(room, input)) return 5;
    if (!batches(room, input)) return 6;
    std::printf("ok line batches, %llu cases, %llu calls\n", room.cases, room.calls);
    return 0;
}
