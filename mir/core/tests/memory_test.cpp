// Tests of MIR.Core module 3, `memory`. Each test covers a class of fault:
// every alignment up to the page at the edges of the committed prefix, the
// doubling commit steps and their clamp at the reservation, the reservation
// bound exactly and one byte over, size products that overflow, nested
// rewinds with the hysteresis decommit, contents across rewinds, page and
// block alignment, distinctness, reuse order and bounds, and the zeroed
// records destroy leaves. No test reads a byte the arena or pool does not
// hand out, so the tests pass identically under the sanitized build.

#include "mir/core/memory.hpp"
#include "mir/core/os.hpp"
#include "mir/core/test.hpp"

namespace mir::core {

namespace {

constexpr usize kibibyte = 1024;
constexpr usize mebibyte = 1024 * 1024;
constexpr usize top = ~static_cast<usize>(0);

[[nodiscard]] usize offset_of(const Arena& arena, const u8* at) {
    uptr address = reinterpret_cast<uptr>(at);
    uptr base = reinterpret_cast<uptr>(arena.range.base);
    return static_cast<usize>(address - base);
}

[[nodiscard]] bool aligned_to(const void* at, usize alignment) {
    uptr address = reinterpret_cast<uptr>(at);
    return (address & static_cast<uptr>(alignment - 1)) == 0;
}

// Rounds by division, independent of align_up.
[[nodiscard]] usize round_up(usize value, usize unit) {
    usize rounded = ((value + unit - 1) / unit) * unit;
    return rounded;
}

// Writes the pattern i -> 31 i + seed (mod 256) over `bytes` and checks it.
void write_pattern(u8* at, usize count, u32 seed) {
    for (usize index = 0; index < count; index += 1) {
        at[index] = static_cast<u8>(31 * index + seed);
    }
}

[[nodiscard]] bool has_pattern(const u8* at, usize count, u32 seed) {
    for (usize index = 0; index < count; index += 1) {
        if (at[index] != static_cast<u8>(31 * index + seed)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool range_is_zero(const Range& range) {
    return range.base == nullptr && range.reserved == 0 && range.committed == 0;
}

// ---- Range -------------------------------------------------------------------

void test_range(Test& test) {
    usize page = os::page_bytes();
    MIR_CHECK(test, range_reserve(0).status == Status::invalid);
    MIR_CHECK(test, range_reserve(top).status == Status::limit);

    Result<Range> made = range_reserve(1);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Range range = made.value;
    MIR_CHECK(test, range.reserved == page && range.committed == 0 && aligned_to(range.base, page));
    range.release();
    MIR_CHECK(test, range_is_zero(range));

    made = range_reserve(mebibyte + 1);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    range = made.value;
    MIR_CHECK(test, range.reserved == round_up(mebibyte + 1, page));
    MIR_CHECK(test, range.commit_to(0) == Status::ok && range.committed == 0);
    MIR_CHECK(test, range.commit_to(1) == Status::ok && range.committed == page);
    MIR_CHECK(test, range.commit_to(page) == Status::ok && range.committed == page);
    MIR_CHECK(test, range.commit_to(page + 1) == Status::ok && range.committed == 2 * page);
    MIR_CHECK(test, range.commit_to(range.reserved + 1) == Status::limit && range.committed == 2 * page);
    MIR_CHECK(test, range.commit_to(top) == Status::limit && range.committed == 2 * page);

    range.base[0] = 0x5a;
    range.base[page - 1] = 0x5b;
    range.base[page] = 0x5c;
    range.base[2 * page - 1] = 0x5d;
    MIR_CHECK(test, range.decommit_to(2 * page) == Status::ok && range.committed == 2 * page);
    MIR_CHECK(test, range.decommit_to(top) == Status::ok && range.committed == 2 * page);
    MIR_CHECK(test, range.decommit_to(page + 1) == Status::ok && range.committed == 2 * page);
    MIR_CHECK(test, range.decommit_to(1) == Status::ok && range.committed == page);
    MIR_CHECK(test, range.base[0] == 0x5a && range.base[page - 1] == 0x5b);
    // Decommitted bytes read as zero when committed again.
    MIR_CHECK(test, range.commit_to(2 * page) == Status::ok && range.committed == 2 * page);
    MIR_CHECK(test, range.base[page] == 0 && range.base[2 * page - 1] == 0);
    MIR_CHECK(test, range.decommit_to(0) == Status::ok && range.committed == 0);
    range.release();
    MIR_CHECK(test, range_is_zero(range));
    // Releasing a zero Range does nothing.
    range.release();
    MIR_CHECK(test, range_is_zero(range));
}

// ---- Arena -------------------------------------------------------------------

[[nodiscard]] bool arena_is_zero(const Arena& arena) {
    return range_is_zero(arena.range) && arena.used == 0 && arena.step == 0;
}

void test_arena_create(Test& test) {
    MIR_CHECK(test, arena_create(0).status == Status::invalid);
    MIR_CHECK(test, arena_create(top).status == Status::limit);
    Result<Arena> made = arena_create(1);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    // The bound is rounded to 16 KiB on every host; nothing is committed.
    MIR_CHECK(test, arena.range.reserved == 16 * kibibyte);
    MIR_CHECK(test, arena.range.committed == 0 && arena.used == 0 && arena.step == arena_first_step);
    arena.destroy();
    MIR_CHECK(test, arena_is_zero(arena));
}

void test_arena_alignments(Test& test) {
    usize page = os::page_bytes();
    for (usize alignment = 1; alignment <= page; alignment *= 2) {
        Result<Arena> made = arena_create(mebibyte);
        MIR_CHECK(test, made.status == Status::ok);
        if (made.status != Status::ok) {
            return;
        }
        Arena arena = made.value;

        // Size 0 at the start: the base, nothing advanced or committed.
        u8* empty = arena.take(0, alignment);
        MIR_CHECK(test, empty == arena.range.base && arena.used == 0 && arena.range.committed == 0);

        // Size 1: the first commit is one step.
        u8* one = arena.take(1, alignment);
        MIR_CHECK(test, one == arena.range.base && aligned_to(one, alignment));
        MIR_CHECK(test, arena.used == 1 && arena.range.committed == arena_first_step);
        one[0] = 0xa1;

        // Size 0 again: the aligned position, nothing advanced.
        usize next = round_up(1, alignment);
        u8* position = arena.take(0, alignment);
        MIR_CHECK(test, offset_of(arena, position) == next && arena.used == 1);

        // Exactly the remaining committed space: no growth.
        usize remaining = arena.range.committed - next;
        u8* rest = arena.take(remaining, alignment);
        MIR_CHECK(test, offset_of(arena, rest) == next && aligned_to(rest, alignment));
        MIR_CHECK(test, arena.used == arena_first_step && arena.range.committed == arena_first_step);
        rest[0] = 0xa2;
        rest[remaining - 1] = 0xa3;

        // One byte more crosses into growth by the doubled step.
        u8* over = arena.take(1, alignment);
        MIR_CHECK(test, offset_of(arena, over) == arena_first_step && aligned_to(over, alignment));
        MIR_CHECK(test, arena.range.committed == arena_first_step + 2 * arena_first_step);
        MIR_CHECK(test, arena.used == arena_first_step + 1 && arena.step == 4 * arena_first_step);
        over[0] = 0xa4;
        MIR_CHECK(test, one[0] == 0xa1 && rest[0] == 0xa2 && rest[remaining - 1] == 0xa3 && over[0] == 0xa4);
        arena.destroy();
        MIR_CHECK(test, arena_is_zero(arena));
    }
}

void test_arena_steps(Test& test) {
    Result<Arena> made = arena_create(64 * mebibyte);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    u8* first = arena.take(1, 1);
    MIR_CHECK(test, first == arena.range.base && arena.range.committed == arena_first_step);
    MIR_CHECK(test, arena.step == 2 * arena_first_step);
    // Each growth past a full prefix commits one step: 128 KiB, 256 KiB, ...
    // doubling to 4 MiB, then 4 MiB again.
    usize expected_step = 2 * arena_first_step;
    for (u32 growth = 0; growth < 9; growth += 1) {
        usize before = arena.range.committed;
        u8* fill_up = arena.take(before - arena.used, 1);
        MIR_CHECK(test, fill_up != nullptr && arena.used == before && arena.range.committed == before);
        u8* across = arena.take(1, 1);
        MIR_CHECK(test, offset_of(arena, across) == before);
        MIR_CHECK(test, arena.range.committed == before + expected_step);
        expected_step = minimum(2 * expected_step, arena_last_step);
        MIR_CHECK(test, arena.step == expected_step);
    }
    MIR_CHECK(test, arena.step == arena_last_step);
    arena.destroy();

    // A take larger than the step commits what it needs, then the step doubles.
    made = arena_create(64 * mebibyte);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    arena = made.value;
    u8* large = arena.take(10 * mebibyte, 1);
    MIR_CHECK(test, large == arena.range.base && arena.range.committed == 10 * mebibyte);
    MIR_CHECK(test, arena.step == 2 * arena_first_step);
    arena.destroy();

    // Growth never commits beyond the reservation: 100 KiB rounds to 112 KiB.
    made = arena_create(100 * kibibyte);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    arena = made.value;
    MIR_CHECK(test, arena.range.reserved == 112 * kibibyte);
    u8* start = arena.take(arena_first_step, 1);
    MIR_CHECK(test, start == arena.range.base && arena.range.committed == arena_first_step);
    u8* clamped = arena.take(1, 1);
    MIR_CHECK(test, clamped != nullptr && arena.range.committed == 112 * kibibyte);
    u8* to_bound = arena.take(arena.range.reserved - arena.used, 1);
    MIR_CHECK(test, to_bound != nullptr && arena.used == arena.range.reserved);
    MIR_CHECK(test, arena.try_take(1, 1).status == Status::limit);
    arena.destroy();
}

void test_arena_bound(Test& test) {
    usize bound = mebibyte;
    Result<Arena> made = arena_create(bound);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    MIR_CHECK(test, arena.range.reserved == bound);

    // One byte over the bound: `limit`, nothing taken, nothing committed.
    Result<u8*> over = arena.try_take(bound + 1, 1);
    MIR_CHECK(test, over.status == Status::limit && over.value == nullptr);
    MIR_CHECK(test, arena.used == 0 && arena.range.committed == 0);
    // Ends that are not representable are `limit` too.
    MIR_CHECK(test, arena.try_take(top, 1).status == Status::limit);
    MIR_CHECK(test, arena.used == 0);

    // Exactly the bound succeeds.
    Result<u8*> whole = arena.try_take(bound, 1);
    MIR_CHECK(test, whole.status == Status::ok && whole.value == arena.range.base);
    MIR_CHECK(test, arena.used == bound && arena.range.committed == bound);
    // At the bound, one more byte is `limit`; a zero size is the end.
    Result<u8*> beyond = arena.try_take(1, 1);
    MIR_CHECK(test, beyond.status == Status::limit && beyond.value == nullptr && arena.used == bound);
    Result<u8*> nothing = arena.try_take(0, 1);
    MIR_CHECK(test, nothing.status == Status::ok && offset_of(arena, nothing.value) == bound);
    MIR_CHECK(test, arena.try_take(top - 8, 1).status == Status::limit && arena.used == bound);

    // Later takes still succeed.
    ArenaMark start = {0};
    arena.release_to(start);
    u8* again = arena.take(16, 8);
    MIR_CHECK(test, again == arena.range.base && arena.used == 16);

    // Alignment can be what crosses the bound.
    u8* almost = arena.take(bound - 1 - arena.used, 1);
    MIR_CHECK(test, almost != nullptr && arena.used == bound - 1);
    MIR_CHECK(test, arena.try_take(1, 2).status == Status::limit && arena.used == bound - 1);
    Result<u8*> last = arena.try_take(1, 1);
    MIR_CHECK(test, last.status == Status::ok && offset_of(arena, last.value) == bound - 1 && arena.used == bound);
    arena.destroy();
    MIR_CHECK(test, arena_is_zero(arena));
}

struct Pair {
    u64 first;
    u64 second;
};

void test_arena_arrays(Test& test) {
    Result<Arena> made = arena_create(mebibyte);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    u8* offset_one = arena.take(1, 1);
    MIR_CHECK(test, offset_one != nullptr);

    // Size products that overflow are `limit`, and nothing is taken.
    Result<u64*> wide = arena.try_take_array<u64>(top / 4);
    MIR_CHECK(test, wide.status == Status::limit && wide.value == nullptr && arena.used == 1);
    Result<u64*> just_over = arena.try_take_array<u64>(top / 8 + 1);
    MIR_CHECK(test, just_over.status == Status::limit && arena.used == 1);
    Result<Pair*> pairs_over = arena.try_take_array<Pair>(top / 16 + 1);
    MIR_CHECK(test, pairs_over.status == Status::limit && arena.used == 1);
    // A product that fits but exceeds the bound is `limit` as well.
    Result<u64*> too_many = arena.try_take_array<u64>(mebibyte / 8);
    MIR_CHECK(test, too_many.status == Status::limit && arena.used == 1);

    // Element alignment and extent.
    Result<u32*> words = arena.try_take_array<u32>(5);
    MIR_CHECK(test, words.status == Status::ok && aligned_to(words.value, 4));
    MIR_CHECK(test, offset_of(arena, reinterpret_cast<u8*>(words.value)) == 4 && arena.used == 24);
    u64* longs = arena.take_array<u64>(3);
    MIR_CHECK(test, aligned_to(longs, 8) && offset_of(arena, reinterpret_cast<u8*>(longs)) == 24 && arena.used == 48);
    Pair* pairs = arena.take_array<Pair>(2);
    MIR_CHECK(test, aligned_to(pairs, alignof(Pair)) && arena.used == 80);
    u8* bytes = arena.take_array<u8>(0);
    MIR_CHECK(test, offset_of(arena, bytes) == 80 && arena.used == 80);
    for (u32 index = 0; index < 5; index += 1) {
        words.value[index] = index;
    }
    longs[2] = 0x0123456789abcdef;
    pairs[1].second = 7;
    MIR_CHECK(test, words.value[4] == 4 && longs[2] == 0x0123456789abcdef && pairs[1].second == 7);
    arena.destroy();
}

void test_arena_marks(Test& test) {
    usize page = os::page_bytes();
    usize run = 3 * mebibyte;
    Result<Arena> made = arena_create(64 * mebibyte);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    u8* head = arena.take(100, 1);
    write_pattern(head, 100, 1);
    ArenaMark outer = arena.mark();
    u8* first = arena.take(run, 16);
    write_pattern(first, run, 2);
    ArenaMark middle = arena.mark();
    u8* second = arena.take(run, 16);
    write_pattern(second, run, 3);
    ArenaMark inner = arena.mark();
    u8* third = arena.take(run, 16);
    write_pattern(third, run, 4);
    MIR_CHECK(test, outer.offset == 100 && middle.offset == offset_of(arena, first) + run);
    MIR_CHECK(test, inner.offset == offset_of(arena, second) + run && arena.used == offset_of(arena, third) + run);

    // Rewinding to the current position changes nothing.
    usize committed = arena.range.committed;
    arena.release_to(arena.mark());
    MIR_CHECK(test, arena.range.committed == committed && arena.used == inner.offset + run);

    // Innermost first. Each rewind decommits beyond the page-rounded mark
    // plus the hysteresis, and only when the prefix extends past it.
    arena.release_to(inner);
    usize keep = round_up(inner.offset, page) + arena_hysteresis;
    MIR_CHECK(test, committed > keep && arena.range.committed == keep && arena.used == inner.offset);
    MIR_CHECK(test, has_pattern(head, 100, 1) && has_pattern(first, run, 2) && has_pattern(second, run, 3));
    // Taking again after the rewind reuses the same storage.
    u8* reused = arena.take(run, 16);
    MIR_CHECK(test, reused == third);
    arena.release_to(inner);

    committed = arena.range.committed;
    arena.release_to(middle);
    keep = round_up(middle.offset, page) + arena_hysteresis;
    MIR_CHECK(test, arena.range.committed == minimum(committed, keep) && arena.used == middle.offset);
    MIR_CHECK(test, has_pattern(head, 100, 1) && has_pattern(first, run, 2));

    committed = arena.range.committed;
    arena.release_to(outer);
    keep = round_up(outer.offset, page) + arena_hysteresis;
    MIR_CHECK(test, arena.range.committed == minimum(committed, keep) && arena.used == outer.offset);
    MIR_CHECK(test, arena.range.committed == page + arena_hysteresis);
    MIR_CHECK(test, has_pattern(head, 100, 1));

    // A rewind within the hysteresis decommits nothing.
    u8* small = arena.take(4096, 16);
    MIR_CHECK(test, small != nullptr);
    committed = arena.range.committed;
    arena.release_to(outer);
    MIR_CHECK(test, arena.range.committed == committed && arena.used == outer.offset);
    arena.destroy();
    MIR_CHECK(test, arena_is_zero(arena));
}

void test_arena_zeroed(Test& test) {
    Result<Arena> made = arena_create(mebibyte);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    ArenaMark start = arena.mark();
    u8* dirty = arena.take(4096, 8);
    write_pattern(dirty, 4096, 9);
    arena.release_to(start);
    u8* clean = arena.take_zeroed(4096, 8);
    MIR_CHECK(test, clean == dirty);
    bool zero = true;
    for (usize index = 0; index < 4096; index += 1) {
        zero = zero && clean[index] == 0;
    }
    MIR_CHECK(test, zero);
    u8* none = arena.take_zeroed(0, 8);
    MIR_CHECK(test, offset_of(arena, none) == 4096 && arena.used == 4096);
    arena.destroy();
}

// ---- PagePool ----------------------------------------------------------------

[[nodiscard]] bool page_pool_is_zero(const PagePool& pool) {
    return range_is_zero(pool.range) && pool.carved == 0 && pool.free_head == nullptr && pool.free_count == 0;
}

void test_page_pool_create(Test& test) {
    MIR_CHECK(test, page_pool_create(0).status == Status::invalid);
    MIR_CHECK(test, page_pool_create(top).status == Status::limit);
    MIR_CHECK(test, page_pool_create(top / page_pool_page_bytes).status == Status::limit);
}

void test_page_pool_small(Test& test) {
    Result<PagePool> made = page_pool_create(5);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    PagePool pool = made.value;
    u8* pages[5] = {};
    for (u32 index = 0; index < 5; index += 1) {
        Result<u8*> page = pool.take_page();
        MIR_CHECK(test, page.status == Status::ok && aligned_to(page.value, page_pool_page_bytes));
        if (page.status != Status::ok) {
            pool.destroy();
            return;
        }
        pages[index] = page.value;
        write_pattern(page.value, page_pool_page_bytes, index);
    }
    bool distinct = true;
    for (u32 i = 0; i < 5; i += 1) {
        for (u32 j = i + 1; j < 5; j += 1) {
            distinct = distinct && pages[i] != pages[j];
        }
    }
    MIR_CHECK(test, distinct && pool.carved == 5);
    // Aligned and distinct pages of one size do not overlap; their contents
    // survive every other page's writes.
    bool intact = true;
    for (u32 index = 0; index < 5; index += 1) {
        intact = intact && has_pattern(pages[index], page_pool_page_bytes, index);
    }
    MIR_CHECK(test, intact);

    // The bound is reached: `limit`, nothing changes.
    Result<u8*> beyond = pool.take_page();
    MIR_CHECK(test, beyond.status == Status::limit && beyond.value == nullptr && pool.carved == 5);

    // Given pages come back last-given first, then the bound holds again.
    pool.give_page(pages[3]);
    pool.give_page(pages[1]);
    MIR_CHECK(test, pool.free_count == 2 && pool.free_head == pages[1]);
    Result<u8*> again = pool.take_page();
    MIR_CHECK(test, again.status == Status::ok && again.value == pages[1] && pool.free_count == 1);
    again = pool.take_page();
    MIR_CHECK(test, again.status == Status::ok && again.value == pages[3] && pool.free_count == 0);
    MIR_CHECK(test, pool.take_page().status == Status::limit);
    MIR_CHECK(test, has_pattern(pages[0], page_pool_page_bytes, 0) && has_pattern(pages[2], page_pool_page_bytes, 2));
    MIR_CHECK(test, has_pattern(pages[4], page_pool_page_bytes, 4));
    // A retaken page is usable in full.
    write_pattern(pages[1], page_pool_page_bytes, 11);
    MIR_CHECK(test, has_pattern(pages[1], page_pool_page_bytes, 11));
    pool.destroy();
    MIR_CHECK(test, page_pool_is_zero(pool));
}

void test_page_pool_runs(Test& test) {
    usize bound = 40;
    Result<PagePool> made = page_pool_create(bound);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    PagePool pool = made.value;
    MIR_CHECK(test, pool.range.reserved == (bound + 1) * page_pool_page_bytes && pool.range.committed == 0);
    u8* pages[40] = {};
    for (usize index = 0; index < bound; index += 1) {
        usize before = pool.range.committed;
        Result<u8*> page = pool.take_page();
        MIR_CHECK(test, page.status == Status::ok && aligned_to(page.value, page_pool_page_bytes));
        if (page.status != Status::ok) {
            pool.destroy();
            return;
        }
        pages[index] = page.value;
        page.value[0] = static_cast<u8>(index);
        page.value[page_pool_page_bytes - 1] = static_cast<u8>(index);
        usize after = pool.range.committed;
        // A commit adds a run of at least 16 pages unless it reaches the end.
        bool run = after == before || after - before >= 16 * page_pool_page_bytes || after == pool.range.reserved;
        MIR_CHECK(test, run);
    }
    MIR_CHECK(test, pool.carved == bound && pool.take_page().status == Status::limit);
    bool distinct = true;
    bool intact = true;
    for (usize i = 0; i < bound; i += 1) {
        intact = intact && pages[i][0] == static_cast<u8>(i) && pages[i][page_pool_page_bytes - 1] == static_cast<u8>(i);
        for (usize j = i + 1; j < bound; j += 1) {
            distinct = distinct && pages[i] != pages[j];
        }
    }
    MIR_CHECK(test, distinct && intact);
    pool.destroy();
    MIR_CHECK(test, page_pool_is_zero(pool));
}

// ---- BlockPool ---------------------------------------------------------------

[[nodiscard]] bool block_pool_is_zero(const BlockPool& pool) {
    return range_is_zero(pool.range) && pool.block_bytes == 0 && pool.carved == 0 && pool.free_head == nullptr;
}

void test_block_pool_create(Test& test) {
    MIR_CHECK(test, block_pool_create(0, 10).status == Status::invalid);
    MIR_CHECK(test, block_pool_create(4, 10).status == Status::invalid);
    MIR_CHECK(test, block_pool_create(12, 10).status == Status::invalid);
    MIR_CHECK(test, block_pool_create(8, 0).status == Status::invalid);
    MIR_CHECK(test, block_pool_create(8, top).status == Status::limit);
    MIR_CHECK(test, block_pool_create(16, top / 16).status == Status::limit);
}

// The most blocks a test pool of 100 holds: 8-byte blocks, 16 KiB / 8.
constexpr usize most_blocks = 2048;

void check_block_pool(Test& test, usize block_bytes) {
    usize bound = 100;
    // The documented capacity: block_bytes * bound rounded up to 16 KiB, in blocks.
    usize capacity = round_up(block_bytes * bound, 16 * kibibyte) / block_bytes;
    usize lowest_bit = block_bytes & (~block_bytes + 1);
    usize alignment = minimum(lowest_bit, static_cast<usize>(16));
    Result<BlockPool> made = block_pool_create(block_bytes, bound);
    MIR_CHECK(test, made.status == Status::ok && capacity >= bound && capacity <= most_blocks);
    if (made.status != Status::ok || capacity > most_blocks) {
        return;
    }
    BlockPool pool = made.value;
    u8* blocks[most_blocks] = {};
    u8 seen[most_blocks] = {};
    bool placed = true;
    for (usize index = 0; index < capacity; index += 1) {
        Result<u8*> block = pool.take();
        if (block.status != Status::ok) {
            placed = false;
            break;
        }
        blocks[index] = block.value;
        // Within the range, on a block boundary, aligned, never seen before.
        uptr offset = reinterpret_cast<uptr>(block.value) - reinterpret_cast<uptr>(pool.range.base);
        usize ordinal = static_cast<usize>(offset) / block_bytes;
        bool fresh = static_cast<usize>(offset) % block_bytes == 0 && ordinal < capacity && seen[ordinal] == 0;
        placed = placed && fresh && aligned_to(block.value, alignment);
        if (fresh) {
            seen[ordinal] = 1;
        }
        write_pattern(block.value, block_bytes, static_cast<u32>(index));
    }
    MIR_CHECK(test, placed && pool.carved == capacity);
    if (!placed) {
        pool.destroy();
        return;
    }
    bool intact = true;
    for (usize index = 0; index < capacity; index += 1) {
        intact = intact && has_pattern(blocks[index], block_bytes, static_cast<u32>(index));
    }
    MIR_CHECK(test, intact);
    Result<u8*> beyond = pool.take();
    MIR_CHECK(test, beyond.status == Status::limit && beyond.value == nullptr && pool.carved == capacity);

    // Given blocks come back most recent first.
    pool.give(blocks[3]);
    pool.give(blocks[capacity - 1]);
    pool.give(blocks[7]);
    Result<u8*> again = pool.take();
    MIR_CHECK(test, again.status == Status::ok && again.value == blocks[7]);
    again = pool.take();
    MIR_CHECK(test, again.status == Status::ok && again.value == blocks[capacity - 1]);
    again = pool.take();
    MIR_CHECK(test, again.status == Status::ok && again.value == blocks[3]);
    MIR_CHECK(test, pool.take().status == Status::limit && pool.free_head == nullptr);
    write_pattern(blocks[7], block_bytes, 77);
    MIR_CHECK(test, has_pattern(blocks[7], block_bytes, 77) && has_pattern(blocks[8], block_bytes, 8));
    pool.destroy();
    MIR_CHECK(test, block_pool_is_zero(pool));
}

void test_block_pool_8(Test& test) { check_block_pool(test, 8); }
void test_block_pool_16(Test& test) { check_block_pool(test, 16); }
void test_block_pool_24(Test& test) { check_block_pool(test, 24); }
void test_block_pool_48(Test& test) { check_block_pool(test, 48); }
void test_block_pool_4096(Test& test) { check_block_pool(test, 4096); }

const TestCase memory_cases[] = {
    {"memory_range", test_range},
    {"memory_arena_create", test_arena_create},
    {"memory_arena_alignments", test_arena_alignments},
    {"memory_arena_steps", test_arena_steps},
    {"memory_arena_bound", test_arena_bound},
    {"memory_arena_arrays", test_arena_arrays},
    {"memory_arena_marks", test_arena_marks},
    {"memory_arena_zeroed", test_arena_zeroed},
    {"memory_page_pool_create", test_page_pool_create},
    {"memory_page_pool_small", test_page_pool_small},
    {"memory_page_pool_runs", test_page_pool_runs},
    {"memory_block_pool_create", test_block_pool_create},
    {"memory_block_pool_8", test_block_pool_8},
    {"memory_block_pool_16", test_block_pool_16},
    {"memory_block_pool_24", test_block_pool_24},
    {"memory_block_pool_48", test_block_pool_48},
    {"memory_block_pool_4096", test_block_pool_4096},
};

} // namespace

extern const Span<const TestCase> memory_tests = {memory_cases, sizeof(memory_cases) / sizeof(memory_cases[0])};

} // namespace mir::core
