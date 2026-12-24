// MIR.Core module 4, `containers`: the non-template parts. The commit-growth
// and index helpers that every Vector, Table and Interner instantiation
// shares, and Bits. The header's comments are the contract.

#include "mir/core/containers.hpp"

namespace mir::core {

namespace containers_internal {

__attribute__((noinline)) void range_grow(Range& range, usize needed, usize limit_bytes) {
    if (needed <= range.committed) {
        return;
    }
    // committed + 64 KiB doubles the committed size along 64 KiB, 192 KiB,
    // 448 KiB, ..., as the arena's steps do, until a step reaches 4 MiB.
    usize step = minimum(range.committed + arena_first_step, arena_last_step);
    usize target = maximum(needed, range.committed + step);
    target = minimum(target, limit_bytes);
    Status status = range.commit_to(target);
    if (status != Status::ok) {
        trap(Fault::memory, MIR_SITE);
    }
}

u32 index_slots_for(u32 entry_bound) {
    require(entry_bound <= index_entry_limit, MIR_SITE);
    u64 slots = index_first_slots;
    u64 needed = static_cast<u64>(entry_bound) * 8;
    while (needed > slots * 7) {
        slots *= 2;
    }
    return static_cast<u32>(slots);
}

Result<Range> index_reserve(usize max_words) {
    Result<usize> bytes = mul(max_words, static_cast<usize>(sizeof(u32)));
    if (bytes.status != Status::ok) {
        return failure<Range>(Status::limit);
    }
    Result<Range> made = range_reserve(bytes.value);
    if (made.status != Status::ok) {
        return made;
    }
    Range range = made.value;
    Status committed = range.commit_to(index_first_slots * sizeof(u32));
    if (committed != Status::ok) {
        range.release();
        return failure<Range>(committed);
    }
    return success(range);
}

namespace {

[[nodiscard]] u32 word_at(const u8* words, usize stride, u32 ordinal) {
    u32 word = 0;
    __builtin_memcpy(&word, words + static_cast<usize>(ordinal) * stride, sizeof(word));
    return word;
}

void place(u32* slots, u32 mask, u32 tag, u32 ordinal) {
    u32 position = index_first_empty(slots, mask, tag);
    slots[position] = ordinal + 1;
}

} // namespace

__attribute__((noinline)) void index_rebuild(u32* slots, u32 slot_count, const u8* hash_words, usize hash_stride, const u8* live_words, usize live_stride, u32 entry_count) {
    MutableBytes all = {reinterpret_cast<u8*>(slots), static_cast<usize>(slot_count) * sizeof(u32)};
    fill(all, 0);
    u32 mask = slot_count - 1;
    // Two loops, so the choice between them is made once.
    if (live_words == nullptr) {
        for (u32 ordinal = 0; ordinal < entry_count; ordinal += 1) {
            place(slots, mask, word_at(hash_words, hash_stride, ordinal), ordinal);
        }
        return;
    }
    for (u32 ordinal = 0; ordinal < entry_count; ordinal += 1) {
        if (word_at(live_words, live_stride, ordinal) != 0) {
            place(slots, mask, word_at(hash_words, hash_stride, ordinal), ordinal);
        }
    }
}

u32 index_first_empty(const u32* slots, u32 mask, u32 tag) {
    u32 position = tag & mask;
    while (slots[position] != 0) {
        position = (position + 1) & mask;
    }
    return position;
}

} // namespace containers_internal

// ---- Bits ----------------------------------------------------------------------

void Bits::set(u32 bit) {
    require(bit < bit_count, MIR_SITE);
    words[bit >> 6] |= static_cast<u64>(1) << (bit & 63);
}

void Bits::clear(u32 bit) {
    require(bit < bit_count, MIR_SITE);
    words[bit >> 6] &= ~(static_cast<u64>(1) << (bit & 63));
}

bool Bits::test(u32 bit) const {
    require(bit < bit_count, MIR_SITE);
    u64 word = words[bit >> 6];
    return ((word >> (bit & 63)) & 1) != 0;
}

u32 Bits::find_next_set(u32 from) const {
    if (from >= bit_count) {
        return bit_count;
    }
    // Bits of the last word at and above bit_count are zero, so the answer
    // found is below bit_count.
    u32 word_index = from >> 6;
    u64 word = words[word_index] & (~static_cast<u64>(0) << (from & 63));
    while (word == 0) {
        word_index += 1;
        if (word_index == word_count) {
            return bit_count;
        }
        word = words[word_index];
    }
    return (word_index << 6) + trailing_zeros(word);
}

// Each word is read before it is written, so `other` may be `*this`.
void Bits::and_with(const Bits& other) {
    require(other.bit_count == bit_count, MIR_SITE);
    for (u32 index = 0; index < word_count; index += 1) {
        words[index] &= other.words[index];
    }
}

void Bits::or_with(const Bits& other) {
    require(other.bit_count == bit_count, MIR_SITE);
    for (u32 index = 0; index < word_count; index += 1) {
        words[index] |= other.words[index];
    }
}

void Bits::and_not(const Bits& other) {
    require(other.bit_count == bit_count, MIR_SITE);
    for (u32 index = 0; index < word_count; index += 1) {
        words[index] &= ~other.words[index];
    }
}

void Bits::clear_all() {
    MutableBytes all = {reinterpret_cast<u8*>(words), static_cast<usize>(word_count) * sizeof(u64)};
    fill(all, 0);
}

Bits bits_in(Arena& arena, u32 bit_count) {
    u32 word_count = static_cast<u32>((static_cast<u64>(bit_count) + 63) >> 6);
    u64* words = arena.take_array<u64>(word_count);
    Bits bits = {words, word_count, bit_count};
    bits.clear_all();
    return bits;
}

} // namespace mir::core
