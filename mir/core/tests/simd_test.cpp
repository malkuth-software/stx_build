// Tests of MIR.Core module 6, `simd`. Every kernel at every level this
// machine supports is compared with a plain byte loop written here, over
// generated inputs of every length 0..257 at every alignment 0..63, with the
// match or difference at every position and absent. The references are those
// loops; no expected value is written by hand except the level spellings,
// which are the interface.
//
// Reads past the end: every length is also run on a span ending at the last
// byte of a committed page that is followed by a reserved, never committed
// page, so such a read faults in the test. A span that ends at a page
// boundary has its alignment fixed by its length, so the alignment sweep runs
// on spans followed by bytes chosen to change the answer if read, and the
// page-end runs carry the fault check.

#include "mir/core/os.hpp"
#include "mir/core/simd.hpp"
#include "mir/core/test.hpp"

namespace mir::core {
namespace {

using simd::Level;

// The lengths swept are 0..longest_span; the alignments 0..alignments - 1.
constexpr usize longest_span = 257;
constexpr usize alignments = 64;
// Bytes after an aligned span that would change the answer if read.
constexpr usize poison_bytes = 64;
// The bytes of one mask block, and the byte-value table of four blocks.
constexpr usize block_bytes = 64;
constexpr usize value_table_bytes = 256;

const Level all_levels[3] = {Level::scalar, Level::vector128, Level::vector256};

// The levels this machine runs are all_levels[0 .. supported_levels()).
[[nodiscard]] usize supported_levels() {
    usize count = static_cast<usize>(simd::hardware_level()) + 1;
    return count;
}

// ---- Generated inputs ----------------------------------------------------

// splitmix64 (Steele, Lea and Flood, "Fast splittable pseudorandom number
// generators", OOPSLA 2014; the constants of its reference code): a
// fixed-seed source of test bytes. Its quality does not bear on validity:
// the references judge every input.
struct Generator {
    u64 state;
};

[[nodiscard]] u64 generate(Generator& generator) {
    generator.state += 0x9e3779b97f4a7c15;
    u64 z = generator.state;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
    z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
    u64 result = z ^ (z >> 31);
    return result;
}

void fill_generated(MutableBytes bytes, Generator& generator) {
    for (usize index = 0; index != bytes.count; ++index) {
        u64 word = generate(generator);
        bytes[index] = static_cast<u8>(word >> 56);
    }
}

// The byte values searched for: both ends, both sides of the sign bit, and
// the values next to the ends.
const u8 probe_values[6] = {0x00, 0x01, 0x7f, 0x80, 0xfe, 0xff};

// Flips that make a byte one bit, the top bit or all bits away from a value:
// the neighbours a carry or borrow leaking between lanes would confuse with
// it.
const u8 neighbour_flips[6] = {0x01, 0x02, 0x7f, 0x80, 0x81, 0xff};

// Fills `bytes` with bytes other than `value`, about three in eight of them
// a neighbour of it.
void fill_without(MutableBytes bytes, u8 value, Generator& generator) {
    for (usize index = 0; index != bytes.count; ++index) {
        u64 word = generate(generator);
        usize selector = static_cast<usize>(word & 15);
        u8 byte = static_cast<u8>(word >> 56);
        if (selector < 6) {
            byte = static_cast<u8>(value ^ neighbour_flips[selector]);
        }
        if (byte == value) {
            byte = static_cast<u8>(value ^ 0x01);
        }
        bytes[index] = byte;
    }
}

// The range bounds tested: both ends and both sides of the sign bit, every
// ordered pair, so six of the sixteen have low > high and one holds every
// byte.
const u8 range_bounds[4] = {0x00, 0x7f, 0x80, 0xff};

[[nodiscard]] bool inside(u8 byte, u8 low, u8 high) {
    bool result = low <= byte && byte <= high;
    return result;
}

// A byte just outside [low, high], above it when `above` and possible;
// requires a range that is not empty and does not hold every byte.
[[nodiscard]] u8 outside_neighbour(u8 low, u8 high, bool above) {
    if (above && high != 0xff) {
        u8 next = static_cast<u8>(high + 1);
        return next;
    }
    if (low != 0) {
        u8 previous = static_cast<u8>(low - 1);
        return previous;
    }
    u8 next = static_cast<u8>(high + 1);
    return next;
}

// Fills `bytes` with bytes outside [low, high], about half of them adjacent
// to a bound; with any bytes when the range is empty or holds every byte.
void fill_outside(MutableBytes bytes, u8 low, u8 high, Generator& generator) {
    bool constrained = low <= high && !(low == 0 && high == 0xff);
    for (usize index = 0; index != bytes.count; ++index) {
        u64 word = generate(generator);
        u8 byte = static_cast<u8>(word >> 56);
        if (constrained && (word & 1) == 0) {
            byte = outside_neighbour(low, high, (word & 2) == 0);
        }
        if (constrained && inside(byte, low, high)) {
            byte = outside_neighbour(low, high, (word & 4) == 0);
        }
        bytes[index] = byte;
    }
}

// ---- References: plain byte loops ----------------------------------------

[[nodiscard]] usize reference_first_byte(Bytes bytes, u8 value) {
    usize index = 0;
    while (index != bytes.count && bytes[index] != value) {
        ++index;
    }
    return index;
}

[[nodiscard]] usize reference_first_in_range(Bytes bytes, u8 low, u8 high) {
    usize index = 0;
    while (index != bytes.count && !inside(bytes[index], low, high)) {
        ++index;
    }
    return index;
}

[[nodiscard]] usize reference_first_difference(Bytes a, Bytes b) {
    usize count = minimum(a.count, b.count);
    usize index = 0;
    while (index != count && a[index] == b[index]) {
        ++index;
    }
    return index;
}

[[nodiscard]] u64 reference_mask_equal(Bytes block, u8 value) {
    u64 bits = 0;
    for (usize index = 0; index != block.count; ++index) {
        if (block[index] == value) {
            bits = bits | (static_cast<u64>(1) << index);
        }
    }
    return bits;
}

[[nodiscard]] u64 reference_mask_in_range(Bytes block, u8 low, u8 high) {
    u64 bits = 0;
    for (usize index = 0; index != block.count; ++index) {
        if (inside(block[index], low, high)) {
            bits = bits | (static_cast<u64>(1) << index);
        }
    }
    return bits;
}

// ---- Guarded memory ------------------------------------------------------

// One reservation of four pages: pages 0 and 2 committed, pages 1 and 3
// reserved and never committed, so a read past the end of page 0 or of page
// 2 faults. Owned by the test that reserves it; released by guarded_release.
struct Guarded {
    u8* base;
    usize page;
};

constexpr usize guarded_pages = 4;

// On failure nothing stays reserved.
[[nodiscard]] Result<Guarded> guarded_reserve() {
    usize page = os::page_bytes();
    usize bytes = guarded_pages * page;
    Result<u8*> reservation = os::reserve(bytes);
    if (reservation.status != Status::ok) {
        return failure<Guarded>(reservation.status);
    }
    u8* base = reservation.value;
    Status first = os::commit(base, page);
    Status second = Status::ok;
    if (first == Status::ok) {
        second = os::commit(base + 2 * page, page);
    }
    if (first != Status::ok || second != Status::ok) {
        Status failed = first;
        if (first == Status::ok) {
            failed = second;
        }
        // The commit's failure is the one reported.
        Status released = os::release(base, bytes);
        static_cast<void>(released);
        return failure<Guarded>(failed);
    }
    Guarded guarded = {base, page};
    return success(guarded);
}

void guarded_release(Test& test, Guarded guarded) {
    Status released = os::release(guarded.base, guarded_pages * guarded.page);
    MIR_CHECK(test, released == Status::ok);
}

// The first byte of committed page 0, and its end (the first byte of guard
// page 1).
[[nodiscard]] u8* first_start(const Guarded& guarded) {
    u8* start = guarded.base;
    return start;
}

[[nodiscard]] u8* first_end(const Guarded& guarded) {
    u8* end = guarded.base + guarded.page;
    return end;
}

// The first byte of committed page 2, and its end (the first byte of guard
// page 3).
[[nodiscard]] u8* second_start(const Guarded& guarded) {
    u8* start = guarded.base + 2 * guarded.page;
    return start;
}

[[nodiscard]] u8* second_end(const Guarded& guarded) {
    u8* end = guarded.base + 3 * guarded.page;
    return end;
}

// ---- Searches: first_byte and first_in_range ------------------------------

enum class Search : u8 {
    byte,
    range,
};

// One search: `value` for Search::byte, `low` and `high` for Search::range.
struct SearchCase {
    Search search;
    u8 value;
    u8 low;
    u8 high;
};

// The case numbered `selector`: the probe values in turn for first_byte,
// the ordered pairs of range_bounds in turn for first_in_range.
[[nodiscard]] SearchCase search_case(Search search, usize selector) {
    u8 value = probe_values[selector % 6];
    usize pair = selector % 16;
    u8 low = range_bounds[pair / 4];
    u8 high = range_bounds[pair % 4];
    SearchCase result = {search, value, low, high};
    return result;
}

[[nodiscard]] usize run_search(Level level, const SearchCase& search, Bytes bytes) {
    switch (search.search) {
    case Search::byte:
        return simd::first_byte_at(level, bytes, search.value);
    case Search::range:
        return simd::first_in_range_at(level, bytes, search.low, search.high);
    }
    trap(Fault::unreachable, MIR_SITE);
}

[[nodiscard]] usize reference_search(const SearchCase& search, Bytes bytes) {
    switch (search.search) {
    case Search::byte:
        return reference_first_byte(bytes, search.value);
    case Search::range:
        return reference_first_in_range(bytes, search.low, search.high);
    }
    trap(Fault::unreachable, MIR_SITE);
}

// A byte that matches the search (none matches an empty range; the
// reference decides): the value, or the range's bounds in turn.
[[nodiscard]] u8 matching_byte(const SearchCase& search, usize position) {
    if (search.search == Search::byte) {
        return search.value;
    }
    if (position % 2 == 0) {
        return search.low;
    }
    return search.high;
}

// Fills `bytes` so that nothing in it matches the search, where the search
// allows that.
void fill_background(MutableBytes bytes, const SearchCase& search, Generator& generator) {
    if (search.search == Search::byte) {
        fill_without(bytes, search.value, generator);
        return;
    }
    fill_outside(bytes, search.low, search.high, generator);
}

// A later position also planted when `position` is even, so a kernel that
// reports a later match of the same or the next vector is caught.
[[nodiscard]] usize second_plant(usize position) {
    usize second = position + 1 + position % 13;
    return second;
}

// Runs the search at `level` on `bytes` as filled, then with a matching byte
// planted at each position in turn (at even positions also a second, later
// one), each against the reference. Leaves `bytes` as it found them.
void sweep_search(Test& test, Level level, MutableBytes bytes, const SearchCase& search) {
    Bytes view = bytes;
    usize found_absent = run_search(level, search, view);
    MIR_CHECK(test, found_absent == reference_search(search, view));
    for (usize position = 0; position != bytes.count; ++position) {
        u8 kept = bytes[position];
        bytes[position] = matching_byte(search, position);
        usize second = second_plant(position);
        bool doubled = position % 2 == 0 && second < bytes.count;
        u8 kept_second = 0;
        if (doubled) {
            kept_second = bytes[second];
            bytes[second] = matching_byte(search, second);
        }
        usize found = run_search(level, search, view);
        MIR_CHECK(test, found == reference_search(search, view));
        if (doubled) {
            bytes[second] = kept_second;
        }
        bytes[position] = kept;
    }
}

// Every length ending at the guard after page 0, then every length at every
// alignment from the start of page 0 followed by matching bytes, at every
// level this machine runs.
void sweep_search_placements(Test& test, Search search) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    Generator generator = {0x5eed000000000006};
    usize levels = supported_levels();
    for (usize level_index = 0; level_index != levels; ++level_index) {
        Level level = all_levels[level_index];
        for (usize count = 0; count <= longest_span; ++count) {
            SearchCase current = search_case(search, count);
            MutableBytes bytes = {first_end(memory) - count, count};
            fill_background(bytes, current, generator);
            sweep_search(test, level, bytes, current);
        }
        for (usize alignment = 0; alignment != alignments; ++alignment) {
            for (usize count = 0; count <= longest_span; ++count) {
                SearchCase current = search_case(search, alignment + count);
                MutableBytes bytes = {first_start(memory) + alignment, count};
                MutableBytes poison = {first_start(memory) + alignment + count, poison_bytes};
                fill_background(bytes, current, generator);
                fill(poison, matching_byte(current, 0));
                sweep_search(test, level, bytes, current);
            }
        }
    }
    guarded_release(test, memory);
}

void test_first_byte(Test& test) {
    sweep_search_placements(test, Search::byte);
}

// The ranges rotate with alignment plus length, so every pair of
// range_bounds meets every length at four alignments and every alignment at
// sixteen lengths; the lane test itself is checked over every pair and every
// byte by test_mask_in_range.
void test_first_in_range(Test& test) {
    sweep_search_placements(test, Search::range);
}

// ---- first_difference ----------------------------------------------------

// The changes made to one side: low bit, top bit, all bits, low seven bits.
const u8 difference_flips[4] = {0x01, 0x80, 0xff, 0x7f};

// Checks first_difference_at at `level` on (a, b) and (b, a) against the
// reference.
void check_difference(Test& test, Level level, Bytes a, Bytes b) {
    usize forward = simd::first_difference_at(level, a, b);
    MIR_CHECK(test, forward == reference_first_difference(a, b));
    usize backward = simd::first_difference_at(level, b, a);
    MIR_CHECK(test, backward == reference_first_difference(b, a));
}

// Runs the kernel on `a` and `b` as they are, then with b[position] changed
// by `flip` at each position below the shorter count in turn (at even
// positions also a second, later change). Leaves both as it found them.
void sweep_difference(Test& test, Level level, Bytes a, MutableBytes b, u8 flip) {
    check_difference(test, level, a, b);
    usize count = minimum(a.count, b.count);
    for (usize position = 0; position != count; ++position) {
        b[position] = static_cast<u8>(b[position] ^ flip);
        usize second = second_plant(position);
        bool doubled = position % 2 == 0 && second < count;
        if (doubled) {
            b[second] = static_cast<u8>(b[second] ^ flip);
        }
        check_difference(test, level, a, b);
        if (doubled) {
            b[second] = static_cast<u8>(b[second] ^ flip);
        }
        b[position] = static_cast<u8>(b[position] ^ flip);
    }
}

// Equal lengths: both spans ending at a guard, then both at every alignment
// (b's alignment a permutation of a's: 37 is odd, so 37a mod 64 takes every
// value) followed by bytes that differ between them.
void test_first_difference(Test& test) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    Generator generator = {0x5eed000000000007};
    usize levels = supported_levels();
    for (usize level_index = 0; level_index != levels; ++level_index) {
        Level level = all_levels[level_index];
        for (usize count = 0; count <= longest_span; ++count) {
            MutableBytes a = {first_end(memory) - count, count};
            MutableBytes b = {second_end(memory) - count, count};
            fill_generated(a, generator);
            copy(b, a);
            sweep_difference(test, level, a, b, difference_flips[count % 4]);
        }
        for (usize alignment = 0; alignment != alignments; ++alignment) {
            usize alignment_b = (alignment * 37) % alignments;
            for (usize count = 0; count <= longest_span; ++count) {
                MutableBytes a = {first_start(memory) + alignment, count};
                MutableBytes b = {second_start(memory) + alignment_b, count};
                MutableBytes poison_a = {first_start(memory) + alignment + count, poison_bytes};
                MutableBytes poison_b = {second_start(memory) + alignment_b + count, poison_bytes};
                fill_generated(a, generator);
                copy(b, a);
                fill(poison_a, 0x00);
                fill(poison_b, 0xff);
                sweep_difference(test, level, a, b, difference_flips[(alignment + count) % 4]);
            }
        }
    }
    guarded_release(test, memory);
}

// Unequal lengths, in both argument orders: the shorter span ends at a
// guard, so comparing beyond the shorter count faults; the longer one's
// extra bytes are generated and must not count.
void test_first_difference_unequal(Test& test) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    Generator generator = {0x5eed000000000008};
    const usize extras[3] = {1, 8, 33};
    usize levels = supported_levels();
    for (usize level_index = 0; level_index != levels; ++level_index) {
        Level level = all_levels[level_index];
        for (usize extra_index = 0; extra_index != 3; ++extra_index) {
            usize extra = extras[extra_index];
            for (usize count = 0; count <= longest_span; ++count) {
                MutableBytes shorter = {first_end(memory) - count, count};
                MutableBytes longer = {second_end(memory) - (count + extra), count + extra};
                MutableBytes longer_extra = {longer.data + count, extra};
                fill_generated(shorter, generator);
                copy(longer, shorter);
                fill_generated(longer_extra, generator);
                sweep_difference(test, level, shorter, longer, difference_flips[count % 4]);
            }
        }
    }
    guarded_release(test, memory);
}

// Overlapping spans, in both directions: a at `region`, b at region + shift
// (and the reverse order through check_difference), over a region of period
// `shift` that makes them equal, then with each byte of the region changed
// in turn.
void test_first_difference_overlap(Test& test) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    Generator generator = {0x5eed000000000009};
    const usize shifts[5] = {1, 7, 16, 31, 63};
    usize levels = supported_levels();
    for (usize level_index = 0; level_index != levels; ++level_index) {
        Level level = all_levels[level_index];
        for (usize shift_index = 0; shift_index != 5; ++shift_index) {
            usize shift = shifts[shift_index];
            for (usize count = 0; count <= longest_span; ++count) {
                MutableBytes region = {first_start(memory), shift + count};
                MutableBytes period = {region.data, shift};
                fill_generated(period, generator);
                for (usize index = shift; index != region.count; ++index) {
                    region[index] = region[index - shift];
                }
                Bytes a = {region.data, count};
                Bytes b = {region.data + shift, count};
                check_difference(test, level, a, b);
                for (usize changed = 0; changed != region.count; ++changed) {
                    region[changed] = static_cast<u8>(region[changed] ^ 0x80);
                    check_difference(test, level, a, b);
                    region[changed] = static_cast<u8>(region[changed] ^ 0x80);
                }
            }
        }
    }
    guarded_release(test, memory);
}

// ---- Block masks ---------------------------------------------------------

// Writes the 256 byte values in order: four blocks whose last byte ends
// where `table` ends.
void fill_value_table(MutableBytes table) {
    for (usize index = 0; index != table.count; ++index) {
        table[index] = static_cast<u8>(index);
    }
}

// Checks mask_equal_at at `level` on each of the four blocks of `table`.
void check_mask_equal_table(Test& test, Level level, Bytes table, u8 value) {
    for (usize offset = 0; offset != value_table_bytes; offset += block_bytes) {
        Bytes block = {table.data + offset, block_bytes};
        u64 bits = simd::mask_equal_at(level, block.data, value);
        MIR_CHECK(test, bits == reference_mask_equal(block, value));
    }
}

void check_mask_in_range_table(Test& test, Level level, Bytes table, u8 low, u8 high) {
    for (usize offset = 0; offset != value_table_bytes; offset += block_bytes) {
        Bytes block = {table.data + offset, block_bytes};
        u64 bits = simd::mask_in_range_at(level, block.data, low, high);
        MIR_CHECK(test, bits == reference_mask_in_range(block, low, high));
    }
}

// Every byte value against the table of all byte values (each block holds
// one match or none), the table ending at a guard and at every alignment
// 1..63, plus an all-match block, a no-match block of neighbours and a
// generated mixed block.
void test_mask_equal(Test& test) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    Generator generator = {0x5eed00000000000a};
    MutableBytes guarded_table = {first_end(memory) - value_table_bytes, value_table_bytes};
    fill_value_table(guarded_table);
    usize levels = supported_levels();
    for (usize level_index = 0; level_index != levels; ++level_index) {
        Level level = all_levels[level_index];
        for (usize value_index = 0; value_index != 256; ++value_index) {
            u8 value = static_cast<u8>(value_index);
            check_mask_equal_table(test, level, guarded_table, value);

            MutableBytes shifted_table = {second_start(memory) + 1 + value_index % 63, value_table_bytes};
            copy(shifted_table, guarded_table);
            check_mask_equal_table(test, level, shifted_table, value);

            MutableBytes block = {first_start(memory) + value_index % alignments, block_bytes};
            fill(block, value);
            u64 all = simd::mask_equal_at(level, block.data, value);
            MIR_CHECK(test, all == reference_mask_equal(block, value));

            fill_without(block, value, generator);
            u64 none = simd::mask_equal_at(level, block.data, value);
            MIR_CHECK(test, none == reference_mask_equal(block, value));

            u64 chosen = generate(generator);
            for (usize index = 0; index != block_bytes; ++index) {
                if (((chosen >> index) & 1) != 0) {
                    block[index] = value;
                }
            }
            u64 mixed = simd::mask_equal_at(level, block.data, value);
            MIR_CHECK(test, mixed == reference_mask_equal(block, value));
        }
    }
    guarded_release(test, memory);
}

// Every pair (low, high) of byte values, low > high included, against the
// table of all byte values (which holds all-inside, none-inside and
// partial blocks for most pairs), the table ending at a guard and at an
// alignment 1..63 that changes with `low`; then all-inside and none-inside
// blocks of generated bytes for the pairs of range_bounds.
void test_mask_in_range(Test& test) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    Generator generator = {0x5eed00000000000b};
    MutableBytes guarded_table = {first_end(memory) - value_table_bytes, value_table_bytes};
    fill_value_table(guarded_table);
    usize levels = supported_levels();
    for (usize level_index = 0; level_index != levels; ++level_index) {
        Level level = all_levels[level_index];
        for (usize low_index = 0; low_index != 256; ++low_index) {
            u8 low = static_cast<u8>(low_index);
            MutableBytes shifted_table = {second_start(memory) + 1 + low_index % 63, value_table_bytes};
            copy(shifted_table, guarded_table);
            for (usize high_index = 0; high_index != 256; ++high_index) {
                u8 high = static_cast<u8>(high_index);
                check_mask_in_range_table(test, level, guarded_table, low, high);
                check_mask_in_range_table(test, level, shifted_table, low, high);
            }
        }
        for (usize pair = 0; pair != 16; ++pair) {
            u8 low = range_bounds[pair / 4];
            u8 high = range_bounds[pair % 4];
            MutableBytes block = {first_start(memory) + pair, block_bytes};
            fill(block, low);
            u64 all = simd::mask_in_range_at(level, block.data, low, high);
            MIR_CHECK(test, all == reference_mask_in_range(block, low, high));
            fill_outside(block, low, high, generator);
            u64 none = simd::mask_in_range_at(level, block.data, low, high);
            MIR_CHECK(test, none == reference_mask_in_range(block, low, high));
        }
    }
    guarded_release(test, memory);
}

// ---- Levels and dispatch -------------------------------------------------

// The spellings are the interface: MIR_SIMD accepts exactly these.
void test_level_name(Test& test) {
    MIR_CHECK(test, equal(simd::level_name(Level::scalar), literal("scalar")));
    MIR_CHECK(test, equal(simd::level_name(Level::vector128), literal("128")));
    MIR_CHECK(test, equal(simd::level_name(Level::vector256), literal("256")));
}

// The selection is stable, never above the hardware, and is the hardware
// level lowered by MIR_SIMD as this test reads it with its own spellings
// (run the test program with MIR_SIMD=scalar, 128 and 256 to exercise each).
void test_selection(Test& test) {
    Level first = simd::selected_level();
    Level second = simd::selected_level();
    MIR_CHECK(test, first == second);
    Level hardware = simd::hardware_level();
    MIR_CHECK(test, hardware == simd::hardware_level());
    MIR_CHECK(test, hardware >= Level::vector128);
#if defined(__aarch64__) || defined(_M_ARM64)
    MIR_CHECK(test, hardware == Level::vector128);
#endif
    MIR_CHECK(test, first <= hardware);
    Level expected = hardware;
    u8 storage[16] = {};
    MutableBytes into = {storage, sizeof(storage)};
    Result<usize> request = os::environment(literal("MIR_SIMD"), into);
    if (request.status == Status::ok) {
        Bytes spelled = {storage, request.value};
        if (equal(spelled, literal("scalar"))) {
            expected = Level::scalar;
        }
        if (equal(spelled, literal("128"))) {
            expected = minimum(Level::vector128, hardware);
        }
        if (equal(spelled, literal("256"))) {
            expected = minimum(Level::vector256, hardware);
        }
    }
    MIR_CHECK(test, first == expected);
}

// The unsuffixed kernels run the selected level, and an explicit level
// above the hardware's runs as the hardware's.
void test_dispatch(Test& test) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    Generator generator = {0x5eed00000000000c};
    Level selected = simd::selected_level();
    Level hardware = simd::hardware_level();
    MutableBytes whole_a = {first_end(memory) - longest_span, longest_span};
    MutableBytes whole_b = {second_end(memory) - longest_span, longest_span};
    fill_generated(whole_a, generator);
    copy(whole_b, whole_a);
    whole_b[longest_span / 2] = static_cast<u8>(whole_b[longest_span / 2] ^ 0x80);
    for (usize count = 0; count <= longest_span; ++count) {
        Bytes a = {first_end(memory) - count, count};
        Bytes b = {second_end(memory) - count, count};
        SearchCase current = search_case(Search::range, count);
        u8 value = probe_values[count % 6];

        usize difference = simd::first_difference(a, b);
        MIR_CHECK(test, difference == simd::first_difference_at(selected, a, b));
        usize difference_high = simd::first_difference_at(Level::vector256, a, b);
        MIR_CHECK(test, difference_high == simd::first_difference_at(hardware, a, b));

        usize byte = simd::first_byte(a, value);
        MIR_CHECK(test, byte == simd::first_byte_at(selected, a, value));
        usize byte_high = simd::first_byte_at(Level::vector256, a, value);
        MIR_CHECK(test, byte_high == simd::first_byte_at(hardware, a, value));

        usize range = simd::first_in_range(a, current.low, current.high);
        MIR_CHECK(test, range == simd::first_in_range_at(selected, a, current.low, current.high));
        usize range_high = simd::first_in_range_at(Level::vector256, a, current.low, current.high);
        MIR_CHECK(test, range_high == simd::first_in_range_at(hardware, a, current.low, current.high));
    }
    const u8* block = first_end(memory) - block_bytes;
    for (usize value_index = 0; value_index != 256; ++value_index) {
        u8 value = static_cast<u8>(value_index);
        u8 high = static_cast<u8>(value | 0x0f);
        u64 equal_bits = simd::mask_equal(block, value);
        MIR_CHECK(test, equal_bits == simd::mask_equal_at(selected, block, value));
        u64 equal_high = simd::mask_equal_at(Level::vector256, block, value);
        MIR_CHECK(test, equal_high == simd::mask_equal_at(hardware, block, value));
        u64 range_bits = simd::mask_in_range(block, value, high);
        MIR_CHECK(test, range_bits == simd::mask_in_range_at(selected, block, value, high));
        u64 range_high = simd::mask_in_range_at(Level::vector256, block, value, high);
        MIR_CHECK(test, range_high == simd::mask_in_range_at(hardware, block, value, high));
    }
    guarded_release(test, memory);
}

const TestCase simd_cases[] = {
    {"simd_level_name", test_level_name},
    {"simd_selection", test_selection},
    {"simd_first_byte", test_first_byte},
    {"simd_first_in_range", test_first_in_range},
    {"simd_first_difference", test_first_difference},
    {"simd_first_difference_unequal", test_first_difference_unequal},
    {"simd_first_difference_overlap", test_first_difference_overlap},
    {"simd_mask_equal", test_mask_equal},
    {"simd_mask_in_range", test_mask_in_range},
    {"simd_dispatch", test_dispatch},
};

} // namespace

extern const Span<const TestCase> simd_tests = {simd_cases, sizeof(simd_cases) / sizeof(simd_cases[0])};

} // namespace mir::core
