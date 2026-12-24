// Tests of MIR.Core module 4, `containers`. Each test covers a class of fault:
// bounds at zero, one and many commit steps with addresses stable across
// growth; cursors that must not see later appends; tables through several
// index rebuilds, with absent, duplicate, removed and re-inserted keys, record
// keys, and a keying that sends every key to one bucket; interned texts that
// are empty or prefixes of each other and must stay valid; bit sets around
// word boundaries against a plain array; a sorted map against a plain sorted
// array; stacks and queues at their bounds; and the two queues across threads
// preserving every producer's order.

#include "mir/core/containers.hpp"
#include "mir/core/memory.hpp"
#include "mir/core/os.hpp"
#include "mir/core/test.hpp"
#include "mir/core/thread.hpp"

namespace mir::core {

namespace {

[[nodiscard]] usize round_up(usize value, usize unit) {
    usize rounded = ((value + unit - 1) / unit) * unit;
    return rounded;
}

[[nodiscard]] bool range_is_zero(const Range& range) {
    return range.base == nullptr && range.reserved == 0 && range.committed == 0;
}

// ---- Vector and Cursor ---------------------------------------------------------

struct CursorTag {};
struct SmallTag {};
struct WideTag {};
struct PointerTag {};
struct TripleTag {};
struct TriplePointerTag {};

void test_cursor(Test& test) {
    Result<Vector<u32, CursorTag>> made = Vector<u32, CursorTag>::create(16);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Vector<u32, CursorTag> vector = made.value;
    Cursor<CursorTag> empty = vector.cursor();
    Id<CursorTag> id = {77};
    MIR_CHECK(test, !empty.next(id) && id.ordinal == 77);
    for (u32 value = 0; value < 5; value += 1) {
        MIR_CHECK(test, vector.push(value * 10).status == Status::ok);
    }
    Cursor<CursorTag> early = vector.cursor();
    for (u32 value = 5; value < 8; value += 1) {
        MIR_CHECK(test, vector.push(value * 10).status == Status::ok);
    }
    u32 seen = 0;
    bool ordered = true;
    while (early.next(id)) {
        ordered = ordered && id.ordinal == seen && vector.at(id) == seen * 10;
        seen += 1;
    }
    MIR_CHECK(test, ordered && seen == 5 && id.ordinal == 4);
    Cursor<CursorTag> late = vector.cursor();
    seen = 0;
    while (late.next(id)) {
        seen += 1;
    }
    MIR_CHECK(test, seen == 8);
    vector.destroy();
}

void test_vector_bounds(Test& test) {
    Result<Vector<u32, SmallTag>> made = Vector<u32, SmallTag>::create(0);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Vector<u32, SmallTag> none = made.value;
    MIR_CHECK(test, range_is_zero(none.range) && none.count == 0 && none.bound == 0);
    Result<Id<SmallTag>> pushed = none.push(1);
    MIR_CHECK(test, pushed.status == Status::limit && none.count == 0);
    Cursor<SmallTag> cursor = none.cursor();
    Id<SmallTag> id = {0};
    MIR_CHECK(test, !cursor.next(id));
    none.destroy();
    MIR_CHECK(test, range_is_zero(none.range) && none.count == 0 && none.bound == 0);

    made = Vector<u32, SmallTag>::create(1);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Vector<u32, SmallTag> one = made.value;
    MIR_CHECK(test, one.range.committed == 0);
    pushed = one.push(42);
    MIR_CHECK(test, pushed.status == Status::ok && pushed.value.ordinal == 0 && one.at(pushed.value) == 42);
    Result<Id<SmallTag>> full = one.push(43);
    MIR_CHECK(test, full.status == Status::limit && one.count == 1 && one.at(pushed.value) == 42);
    // A reference from `at` is writable.
    one.at(pushed.value) = 44;
    MIR_CHECK(test, one.at(pushed.value) == 44);
    one.destroy();
    MIR_CHECK(test, range_is_zero(one.range) && one.count == 0 && one.bound == 0);
}

void test_vector_growth(Test& test) {
    usize page = os::page_bytes();
    u32 bound = 1500000;
    Result<Vector<u64, WideTag>> made = Vector<u64, WideTag>::create(bound);
    Result<Vector<const u64*, PointerTag>> addresses_made = Vector<const u64*, PointerTag>::create(bound);
    MIR_CHECK(test, made.status == Status::ok && addresses_made.status == Status::ok);
    if (made.status != Status::ok || addresses_made.status != Status::ok) {
        return;
    }
    Vector<u64, WideTag> vector = made.value;
    Vector<const u64*, PointerTag> addresses = addresses_made.value;
    // The committed sizes the doubling steps give for 8-byte elements pushed
    // one at a time: 64 KiB (2^k - 1) until a step reaches 4 MiB, then 4 MiB
    // steps, the last clamped at the bound rounded up to a page.
    usize bound_bytes = static_cast<usize>(bound) * sizeof(u64);
    usize expected[] = {65536, 196608, 458752, 983040, 2031616, 4128768, 8323072, round_up(bound_bytes, page)};
    usize expected_count = sizeof(expected) / sizeof(expected[0]);
    usize growths = 0;
    bool steps = true;
    usize committed = 0;
    for (u32 index = 0; index < bound; index += 1) {
        Result<Id<WideTag>> pushed = vector.push(static_cast<u64>(index) * 3 + 1);
        if (pushed.status != Status::ok || pushed.value.ordinal != index) {
            steps = false;
            break;
        }
        if (vector.range.committed != committed) {
            steps = steps && growths < expected_count && vector.range.committed == expected[growths];
            growths += 1;
            committed = vector.range.committed;
        }
        Result<Id<PointerTag>> recorded = addresses.push(&vector.at(pushed.value));
        steps = steps && recorded.status == Status::ok;
    }
    MIR_CHECK(test, steps && growths == expected_count && vector.count == bound);
    MIR_CHECK(test, vector.push(0).status == Status::limit && vector.count == bound);
    bool stable = true;
    Cursor<WideTag> cursor = vector.cursor();
    Id<WideTag> id = {0};
    while (cursor.next(id)) {
        Id<PointerTag> address_id = {id.ordinal};
        stable = stable && addresses.at(address_id) == &vector.at(id) && vector.at(id) == static_cast<u64>(id.ordinal) * 3 + 1;
    }
    MIR_CHECK(test, stable);
    vector.destroy();
    addresses.destroy();
}

struct Triple {
    u32 a;
    u32 b;
    u32 c;
};

void test_vector_odd_size(Test& test) {
    u32 bound = 100000;
    Result<Vector<Triple, TripleTag>> made = Vector<Triple, TripleTag>::create(bound);
    Result<Vector<const Triple*, TriplePointerTag>> addresses_made = Vector<const Triple*, TriplePointerTag>::create(bound);
    MIR_CHECK(test, made.status == Status::ok && addresses_made.status == Status::ok);
    if (made.status != Status::ok || addresses_made.status != Status::ok) {
        return;
    }
    Vector<Triple, TripleTag> vector = made.value;
    Vector<const Triple*, TriplePointerTag> addresses = addresses_made.value;
    bool pushed_all = true;
    for (u32 index = 0; index < bound; index += 1) {
        Triple value = {index, ~index, index * 7};
        Result<Id<TripleTag>> pushed = vector.push(value);
        pushed_all = pushed_all && pushed.status == Status::ok;
        if (pushed.status != Status::ok) {
            break;
        }
        pushed_all = pushed_all && addresses.push(&vector.at(pushed.value)).status == Status::ok;
    }
    MIR_CHECK(test, pushed_all && vector.count == bound);
    MIR_CHECK(test, vector.range.committed <= round_up(static_cast<usize>(bound) * sizeof(Triple), os::page_bytes()));
    bool stable = true;
    for (u32 index = 0; index < vector.count; index += 1) {
        Id<TripleTag> id = {index};
        Id<TriplePointerTag> address_id = {index};
        const Triple& element = vector.at(id);
        stable = stable && addresses.at(address_id) == &element && element.a == index && element.b == ~index && element.c == index * 7;
    }
    MIR_CHECK(test, stable);
    vector.destroy();
    addresses.destroy();
}

// ---- Buffer --------------------------------------------------------------------

void test_buffer(Test& test) {
    u32 storage[4] = {};
    Span<u32> storage_span = {storage, 4};
    Buffer<u32> buffer = buffer_over(storage_span);
    MIR_CHECK(test, buffer.data == storage && buffer.count == 0 && buffer.capacity == 4);
    for (u32 value = 1; value <= 4; value += 1) {
        MIR_CHECK(test, buffer.push(value) == Status::ok);
    }
    MIR_CHECK(test, buffer.push(5) == Status::limit && buffer.count == 4);
    Span<u32> live = buffer.live();
    MIR_CHECK(test, live.data == storage && live.count == 4 && live[0] == 1 && live[3] == 4);
    buffer.clear();
    MIR_CHECK(test, buffer.count == 0 && buffer.capacity == 4 && buffer.live().count == 0);
    MIR_CHECK(test, buffer.push(9) == Status::ok && storage[0] == 9);

    Span<u32> nothing = {nullptr, 0};
    Buffer<u32> empty = buffer_over(nothing);
    MIR_CHECK(test, empty.push(1) == Status::limit && empty.count == 0);

    Result<Arena> arena_made = arena_create(64 * 1024);
    MIR_CHECK(test, arena_made.status == Status::ok);
    if (arena_made.status != Status::ok) {
        return;
    }
    Arena arena = arena_made.value;
    Buffer<u64> in_arena = buffer_in<u64>(arena, 3);
    MIR_CHECK(test, in_arena.capacity == 3 && in_arena.count == 0);
    MIR_CHECK(test, in_arena.push(1) == Status::ok && in_arena.push(2) == Status::ok && in_arena.push(3) == Status::ok);
    MIR_CHECK(test, in_arena.push(4) == Status::limit && in_arena.live()[2] == 3);
    arena.destroy();
}

// ---- Table ---------------------------------------------------------------------

struct IntTag {};
struct SmallTableTag {};

// Distinct keys: an odd multiplier is a bijection modulo 2^64.
[[nodiscard]] u64 key_of(u32 k) {
    return static_cast<u64>(k) * 0x9e3779b97f4a7c15 + 1;
}

void test_table_integers(Test& test) {
    u32 bound = 8000;
    Result<Table<u64, u64, IntTag>> made = Table<u64, u64, IntTag>::create(bound);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Table<u64, u64, IntTag> table = made.value;
    MIR_CHECK(test, table.index_slots == 16 && table.live_count == 0);

    // 4000 keys: the index doubles from 16 to 8192 slots (9 rebuilds).
    u32 first_count = 4000;
    bool inserted = true;
    u32 rebuilds = 0;
    u32 slots = table.index_slots;
    for (u32 k = 0; k < first_count; k += 1) {
        Result<Id<IntTag>> id = table.insert(key_of(k), k);
        inserted = inserted && id.status == Status::ok && id.value.ordinal == k;
        if (table.index_slots != slots) {
            rebuilds += 1;
            slots = table.index_slots;
        }
        bool within = static_cast<u64>(table.entries.count) * 8 <= static_cast<u64>(table.index_slots) * 7;
        inserted = inserted && within;
    }
    MIR_CHECK(test, inserted && rebuilds == 9 && table.index_slots == 8192 && table.live_count == first_count);

    bool found = true;
    for (u32 k = 0; k < first_count; k += 1) {
        Result<Id<IntTag>> id = table.find(key_of(k));
        found = found && id.status == Status::ok && id.value.ordinal == k && table.value(id.value) == k && table.key(id.value) == key_of(k);
    }
    MIR_CHECK(test, found);
    bool absent = true;
    for (u32 k = first_count; k < 2 * first_count; k += 1) {
        absent = absent && table.find(key_of(k)).status == Status::missing;
    }
    MIR_CHECK(test, absent);

    // A duplicate returns the first Id with `exists` and changes nothing.
    Result<Id<IntTag>> duplicate = table.insert(key_of(5), 999);
    MIR_CHECK(test, duplicate.status == Status::exists && duplicate.value.ordinal == 5 && table.value(duplicate.value) == 5);
    MIR_CHECK(test, table.entries.count == first_count);

    // Remove every third key.
    u32 removed = 0;
    for (u32 k = 0; k < first_count; k += 3) {
        Id<IntTag> id = {k};
        table.remove(id);
        removed += 1;
    }
    Id<IntTag> again = {0};
    table.remove(again);
    MIR_CHECK(test, table.live_count == first_count - removed);
    bool after_removal = true;
    for (u32 k = 0; k < first_count; k += 1) {
        Result<Id<IntTag>> id = table.find(key_of(k));
        Id<IntTag> ordinal = {k};
        if (k % 3 == 0) {
            after_removal = after_removal && id.status == Status::missing && !table.is_live(ordinal);
        } else {
            after_removal = after_removal && id.status == Status::ok && id.value.ordinal == k && table.is_live(ordinal);
        }
    }
    MIR_CHECK(test, after_removal);

    // Re-inserting a removed key gives a new Id at the end.
    Result<Id<IntTag>> reinserted = table.insert(key_of(0), 1234);
    MIR_CHECK(test, reinserted.status == Status::ok && reinserted.value.ordinal == first_count);
    Result<Id<IntTag>> refound = table.find(key_of(0));
    MIR_CHECK(test, refound.status == Status::ok && refound.value.ordinal == first_count && table.value(refound.value) == 1234);

    // More keys until a rebuild drops the dead entries: 7169 entries need
    // 16384 slots.
    bool grown = true;
    for (u32 k = first_count; k < 7500; k += 1) {
        Result<Id<IntTag>> id = table.insert(key_of(k), k);
        grown = grown && id.status == Status::ok;
    }
    MIR_CHECK(test, grown && table.index_slots == 16384);
    bool everything = true;
    for (u32 k = 0; k < 7500; k += 1) {
        Result<Id<IntTag>> id = table.find(key_of(k));
        bool dead = k != 0 && k < first_count && k % 3 == 0;
        if (dead) {
            everything = everything && id.status == Status::missing;
        } else {
            everything = everything && id.status == Status::ok && table.key(id.value) == key_of(k);
        }
    }
    MIR_CHECK(test, everything);

    // Iteration is insertion order: the first 4000 keys with every third
    // removed, then key 0 again, then 4000..7499.
    Cursor<IntTag> cursor = table.cursor();
    Id<IntTag> id = {0};
    u32 position = 0;
    bool in_order = true;
    while (cursor.next(id)) {
        in_order = in_order && id.ordinal == position;
        u64 expected = 0;
        bool live = true;
        if (position < first_count) {
            expected = key_of(position);
            live = position % 3 != 0;
        } else if (position == first_count) {
            expected = key_of(0);
        } else {
            expected = key_of(position - 1);
        }
        in_order = in_order && table.key(id) == expected && table.is_live(id) == live;
        position += 1;
    }
    MIR_CHECK(test, in_order && position == 7501);
    table.destroy();
    MIR_CHECK(test, range_is_zero(table.index) && range_is_zero(table.entries.range) && table.index_slots == 0 && table.live_count == 0);
}

void test_table_bound(Test& test) {
    Result<Table<u64, u64, SmallTableTag>> made = Table<u64, u64, SmallTableTag>::create(20);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Table<u64, u64, SmallTableTag> table = made.value;
    bool filled = true;
    for (u32 k = 0; k < 20; k += 1) {
        filled = filled && table.insert(key_of(k), k).status == Status::ok;
    }
    MIR_CHECK(test, filled);
    MIR_CHECK(test, table.insert(key_of(20), 20).status == Status::limit && table.entries.count == 20);
    // `exists` takes precedence over `limit`.
    Result<Id<SmallTableTag>> present = table.insert(key_of(3), 0);
    MIR_CHECK(test, present.status == Status::exists && present.value.ordinal == 3);
    MIR_CHECK(test, table.find(key_of(20)).status == Status::missing);
    table.destroy();

    made = Table<u64, u64, SmallTableTag>::create(0);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    table = made.value;
    MIR_CHECK(test, table.insert(1, 1).status == Status::limit && table.find(1).status == Status::missing);
    table.destroy();
    Result<Table<u64, u64, SmallTableTag>> oversize = Table<u64, u64, SmallTableTag>::create(containers_internal::index_entry_limit + 1);
    MIR_CHECK(test, oversize.status == Status::limit);
}

// Two fields of 4 bytes: 8 bytes without padding, hashed as table_hash_u64.
struct PointKey {
    u32 x;
    u32 y;
};
struct PointTag {};
struct TripleKeyTag {};

void test_table_records(Test& test) {
    Result<Table<PointKey, u32, PointTag>> made = Table<PointKey, u32, PointTag>::create(4000);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Table<PointKey, u32, PointTag> table = made.value;
    bool inserted = true;
    for (u32 x = 0; x < 60; x += 1) {
        for (u32 y = 0; y < 60; y += 1) {
            PointKey key = {x, y};
            inserted = inserted && table.insert(key, x * 60 + y).status == Status::ok;
        }
    }
    MIR_CHECK(test, inserted && table.live_count == 3600);
    bool found = true;
    for (u32 x = 0; x < 61; x += 1) {
        for (u32 y = 0; y < 61; y += 1) {
            PointKey key = {x, y};
            Result<Id<PointTag>> id = table.find(key);
            if (x < 60 && y < 60) {
                found = found && id.status == Status::ok && table.value(id.value) == x * 60 + y && id.value.ordinal == x * 60 + y;
            } else {
                found = found && id.status == Status::missing;
            }
        }
    }
    MIR_CHECK(test, found);
    PointKey swapped = {7, 3};
    Result<Id<PointTag>> duplicate = table.insert(swapped, 0);
    MIR_CHECK(test, duplicate.status == Status::exists && duplicate.value.ordinal == 7 * 60 + 3);
    table.destroy();

    // Twelve bytes: hashed by table_hash over the bytes.
    Result<Table<Triple, u32, TripleKeyTag>> triples_made = Table<Triple, u32, TripleKeyTag>::create(1000);
    MIR_CHECK(test, triples_made.status == Status::ok);
    if (triples_made.status != Status::ok) {
        return;
    }
    Table<Triple, u32, TripleKeyTag> triples = triples_made.value;
    bool triples_ok = true;
    for (u32 k = 0; k < 900; k += 1) {
        Triple key = {k, k * 3, 5};
        triples_ok = triples_ok && triples.insert(key, k).status == Status::ok;
    }
    for (u32 k = 0; k < 900; k += 1) {
        Triple key = {k, k * 3, 5};
        Triple other = {k, k * 3, 6};
        Result<Id<TripleKeyTag>> id = triples.find(key);
        triples_ok = triples_ok && id.status == Status::ok && triples.value(id.value) == k;
        triples_ok = triples_ok && triples.find(other).status == Status::missing;
    }
    MIR_CHECK(test, triples_ok);
    triples.destroy();
}

// Every key in one bucket: the probe sequence alone separates them.
struct OneBucket {
    [[nodiscard]] static u64 hash(const u64& key) {
        (void)key;
        return 0x5555;
    }
    [[nodiscard]] static bool equal(const u64& a, const u64& b) {
        return a == b;
    }
};
struct BucketTag {};

void test_table_one_bucket(Test& test) {
    Result<Table<u64, u32, BucketTag, OneBucket>> made = Table<u64, u32, BucketTag, OneBucket>::create(300);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Table<u64, u32, BucketTag, OneBucket> table = made.value;
    bool inserted = true;
    for (u32 k = 0; k < 300; k += 1) {
        Result<Id<BucketTag>> id = table.insert(1000 + k, k);
        inserted = inserted && id.status == Status::ok && id.value.ordinal == k;
    }
    MIR_CHECK(test, inserted && table.index_slots == 512);
    for (u32 k = 0; k < 300; k += 2) {
        Id<BucketTag> id = {k};
        table.remove(id);
    }
    bool found = true;
    for (u32 k = 0; k < 310; k += 1) {
        Result<Id<BucketTag>> id = table.find(1000 + k);
        if (k < 300 && k % 2 == 1) {
            found = found && id.status == Status::ok && table.value(id.value) == k;
        } else {
            found = found && id.status == Status::missing;
        }
    }
    MIR_CHECK(test, found && table.live_count == 150);
    MIR_CHECK(test, table.insert(1001, 0).status == Status::exists);
    table.destroy();
}

// ---- Interner ------------------------------------------------------------------

struct SymbolTag {};

// "n" followed by the decimal digits of `value`; returns the count written.
[[nodiscard]] usize number_text(u8* out, u32 value) {
    u8 reversed[10] = {};
    usize digits = 0;
    u32 rest = value;
    do {
        reversed[digits] = static_cast<u8>('0' + rest % 10);
        digits += 1;
        rest /= 10;
    } while (rest != 0);
    out[0] = 'n';
    for (usize index = 0; index < digits; index += 1) {
        out[1 + index] = reversed[digits - 1 - index];
    }
    return digits + 1;
}

void test_interner(Test& test) {
    Result<Interner<SymbolTag>> made = Interner<SymbolTag>::create(2000, 1024 * 1024);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Interner<SymbolTag> interner = made.value;
    Result<Id<SymbolTag>> empty = interner.intern(literal(""));
    MIR_CHECK(test, empty.status == Status::ok && empty.value.ordinal == 0 && interner.text(empty.value).count == 0);
    Result<Id<SymbolTag>> empty_again = interner.intern(literal(""));
    MIR_CHECK(test, empty_again.status == Status::ok && empty_again.value.ordinal == 0);

    Result<Id<SymbolTag>> a = interner.intern(literal("a"));
    Result<Id<SymbolTag>> ab = interner.intern(literal("ab"));
    Result<Id<SymbolTag>> abc = interner.intern(literal("abc"));
    Result<Id<SymbolTag>> abcd = interner.intern(literal("abcd"));
    MIR_CHECK(test, a.value.ordinal == 1 && ab.value.ordinal == 2 && abc.value.ordinal == 3 && abcd.value.ordinal == 4);
    MIR_CHECK(test, interner.intern(literal("ab")).value.ordinal == 2);
    MIR_CHECK(test, interner.find(literal("abcde")).status == Status::missing);
    MIR_CHECK(test, interner.find(literal("abc")).status == Status::ok && interner.find(literal("abc")).value.ordinal == 3);
    MIR_CHECK(test, equal(interner.text(abc.value), literal("abc")) && equal(interner.text(a.value), literal("a")));
    // A text of the Interner itself interns to its own handle.
    Result<Id<SymbolTag>> own = interner.intern(interner.text(abcd.value));
    MIR_CHECK(test, own.status == Status::ok && own.value.ordinal == 4);
    Bytes saved = interner.text(abc.value);

    // Many more texts: the index rebuilds; earlier texts stay where they are.
    u32 numbers = 1500;
    bool interned = true;
    for (u32 k = 0; k < numbers; k += 1) {
        u8 text[16] = {};
        usize count = number_text(text, k);
        Bytes view = {text, count};
        Result<Id<SymbolTag>> id = interner.intern(view);
        interned = interned && id.status == Status::ok && id.value.ordinal == 5 + k;
    }
    MIR_CHECK(test, interned && interner.index_slots == 2048);
    MIR_CHECK(test, interner.text(abc.value).data == saved.data && equal(saved, literal("abc")));
    bool found = true;
    for (u32 k = 0; k < numbers; k += 1) {
        u8 text[16] = {};
        usize count = number_text(text, k);
        Bytes view = {text, count};
        Result<Id<SymbolTag>> id = interner.find(view);
        found = found && id.status == Status::ok && id.value.ordinal == 5 + k && equal(interner.text(id.value), view);
    }
    MIR_CHECK(test, found);

    // First-interned order, with the bytes contiguous in that order.
    Cursor<SymbolTag> cursor = interner.cursor();
    Id<SymbolTag> id = {0};
    u32 position = 0;
    bool ordered = true;
    const u8* next_byte = interner.bytes.base;
    while (cursor.next(id)) {
        Bytes text = interner.text(id);
        ordered = ordered && id.ordinal == position && text.data == next_byte;
        next_byte = text.data + text.count;
        position += 1;
    }
    MIR_CHECK(test, ordered && position == 5 + numbers);
    MIR_CHECK(test, static_cast<u64>(next_byte - interner.bytes.base) == interner.byte_count);
    interner.destroy();
    MIR_CHECK(test, range_is_zero(interner.bytes) && range_is_zero(interner.index) && interner.byte_count == 0);
}

void test_interner_bounds(Test& test) {
    Result<Interner<SymbolTag>> made = Interner<SymbolTag>::create(3, 100);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Interner<SymbolTag> symbols = made.value;
    MIR_CHECK(test, symbols.intern(literal("a")).status == Status::ok);
    MIR_CHECK(test, symbols.intern(literal("b")).status == Status::ok);
    MIR_CHECK(test, symbols.intern(literal("c")).status == Status::ok);
    MIR_CHECK(test, symbols.intern(literal("d")).status == Status::limit && symbols.records.count == 3);
    MIR_CHECK(test, symbols.intern(literal("a")).status == Status::ok);
    symbols.destroy();

    made = Interner<SymbolTag>::create(10, 5);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Interner<SymbolTag> bytes = made.value;
    MIR_CHECK(test, bytes.intern(literal("abc")).status == Status::ok);
    MIR_CHECK(test, bytes.intern(literal("de")).status == Status::ok && bytes.byte_count == 5);
    MIR_CHECK(test, bytes.intern(literal("f")).status == Status::limit && bytes.byte_count == 5 && bytes.records.count == 2);
    MIR_CHECK(test, bytes.intern(literal("")).status == Status::ok && bytes.records.count == 3);
    MIR_CHECK(test, bytes.intern(literal("abc")).status == Status::ok && bytes.records.count == 3);
    bytes.destroy();

    made = Interner<SymbolTag>::create(10, 0);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Interner<SymbolTag> no_bytes = made.value;
    Result<Id<SymbolTag>> empty = no_bytes.intern(literal(""));
    MIR_CHECK(test, empty.status == Status::ok && no_bytes.text(empty.value).count == 0);
    MIR_CHECK(test, no_bytes.intern(literal("a")).status == Status::limit);
    no_bytes.destroy();
}

// ---- Bits ----------------------------------------------------------------------

constexpr u32 most_bits = 1000;

// The first set position at or after `from` in a plain array, or `count`.
[[nodiscard]] u32 reference_next(const u8* reference, u32 count, u32 from) {
    for (u32 bit = from; bit < count; bit += 1) {
        if (reference[bit] != 0) {
            return bit;
        }
    }
    return count;
}

[[nodiscard]] bool matches(const Bits& bits, const u8* reference) {
    for (u32 bit = 0; bit < bits.bit_count; bit += 1) {
        if (bits.test(bit) != (reference[bit] != 0)) {
            return false;
        }
    }
    for (u32 from = 0; from <= bits.bit_count + 2; from += 1) {
        if (bits.find_next_set(from) != reference_next(reference, bits.bit_count, from)) {
            return false;
        }
    }
    // The bits of the last word at and above bit_count stay zero.
    u32 used = bits.bit_count % 64;
    if (used != 0 && (bits.words[bits.word_count - 1] >> used) != 0) {
        return false;
    }
    return true;
}

void check_bits(Test& test, u32 count) {
    Result<Arena> made = arena_create(64 * 1024);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    Bits a = bits_in(arena, count);
    Bits b = bits_in(arena, count);
    Bits c = bits_in(arena, count);
    MIR_CHECK(test, a.bit_count == count && a.word_count == (count + 63) / 64);
    MIR_CHECK(test, a.find_next_set(0) == count);
    u8 in_a[most_bits] = {};
    u8 in_b[most_bits] = {};
    u8 expected[most_bits] = {};
    for (u32 bit = 0; bit < count; bit += 1) {
        if (bit % 7 == 0 || bit == count - 1) {
            a.set(bit);
            in_a[bit] = 1;
        }
        if (bit % 3 == 0) {
            b.set(bit);
            in_b[bit] = 1;
        }
    }
    MIR_CHECK(test, matches(a, in_a) && matches(b, in_b) && matches(c, expected));

    c.or_with(a);
    c.and_with(b);
    for (u32 bit = 0; bit < count; bit += 1) {
        expected[bit] = static_cast<u8>(in_a[bit] & in_b[bit]);
    }
    MIR_CHECK(test, matches(c, expected));

    c.clear_all();
    c.or_with(a);
    c.or_with(b);
    for (u32 bit = 0; bit < count; bit += 1) {
        expected[bit] = static_cast<u8>(in_a[bit] | in_b[bit]);
    }
    MIR_CHECK(test, matches(c, expected));

    c.clear_all();
    c.or_with(a);
    c.and_not(b);
    for (u32 bit = 0; bit < count; bit += 1) {
        expected[bit] = static_cast<u8>(in_a[bit] & (in_b[bit] ^ 1));
    }
    MIR_CHECK(test, matches(c, expected));

    // With itself: and and or change nothing, and-not empties.
    c.and_with(c);
    c.or_with(c);
    MIR_CHECK(test, matches(c, expected));
    c.and_not(c);
    MIR_CHECK(test, c.find_next_set(0) == count);

    // Clearing a set bit, and the first and last bits.
    a.clear(0);
    in_a[0] = 0;
    MIR_CHECK(test, !a.test(0) && matches(a, in_a));
    a.set(0);
    in_a[0] = 1;
    MIR_CHECK(test, a.test(0) && matches(a, in_a));
    a.clear(count - 1);
    in_a[count - 1] = 0;
    MIR_CHECK(test, !a.test(count - 1) && matches(a, in_a));
    arena.destroy();
}

void test_bits_1(Test& test) { check_bits(test, 1); }
void test_bits_63(Test& test) { check_bits(test, 63); }
void test_bits_64(Test& test) { check_bits(test, 64); }
void test_bits_65(Test& test) { check_bits(test, 65); }
void test_bits_1000(Test& test) { check_bits(test, 1000); }

// ---- SortedMap -----------------------------------------------------------------

void test_sorted_map(Test& test) {
    Result<SortedMap<u32, u32>> made = SortedMap<u32, u32>::create(64);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    SortedMap<u32, u32> map = made.value;
    // The reference: a plain array indexed by key, last assignment winning.
    u32 key_range = 50;
    u32 reference[50] = {};
    u8 present[50] = {};
    u32 state = 12345;
    bool assigned = true;
    for (u32 step = 0; step < 300; step += 1) {
        state = state * 1664525 + 1013904223;
        u32 key = (state >> 8) % key_range;
        assigned = assigned && map.assign(key, step) == Status::ok;
        reference[key] = step;
        present[key] = 1;
    }
    MIR_CHECK(test, assigned);

    Span<const SortedMap<u32, u32>::Entry> entries = map.in_order();
    usize position = 0;
    bool sorted = true;
    for (u32 key = 0; key < key_range; key += 1) {
        if (present[key] == 0) {
            continue;
        }
        sorted = sorted && position < entries.count && entries[position].key == key && entries[position].value == reference[key];
        position += 1;
    }
    MIR_CHECK(test, sorted && position == entries.count);

    bool lookups = true;
    for (u32 query = 0; query < key_range + 10; query += 1) {
        Result<u32> found = map.find(query);
        bool there = query < key_range && present[query] != 0;
        if (there) {
            lookups = lookups && found.status == Status::ok && found.value == reference[query];
        } else {
            lookups = lookups && found.status == Status::missing;
        }
        // The greatest present key <= query, by a scan of the reference.
        bool any = false;
        u32 best = 0;
        for (u32 key = 0; key <= query && key < key_range; key += 1) {
            if (present[key] != 0) {
                any = true;
                best = key;
            }
        }
        Result<SortedMap<u32, u32>::Entry> below = map.floor(query);
        if (any) {
            lookups = lookups && below.status == Status::ok && below.value.key == best && below.value.value == reference[best];
        } else {
            lookups = lookups && below.status == Status::missing;
        }
    }
    MIR_CHECK(test, lookups);
    map.destroy();

    // The bound, replacement at the bound, and floor at both ends.
    made = SortedMap<u32, u32>::create(4);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    SortedMap<u32, u32> small = made.value;
    MIR_CHECK(test, small.assign(30, 3) == Status::ok && small.assign(10, 1) == Status::ok);
    MIR_CHECK(test, small.assign(0xffffffff, 9) == Status::ok && small.assign(20, 2) == Status::ok);
    MIR_CHECK(test, small.assign(25, 0) == Status::limit && small.in_order().count == 4);
    MIR_CHECK(test, small.assign(20, 22) == Status::ok && small.find(20).value == 22);
    MIR_CHECK(test, small.floor(9).status == Status::missing);
    MIR_CHECK(test, small.floor(10).status == Status::ok && small.floor(10).value.key == 10);
    MIR_CHECK(test, small.floor(29).value.key == 20 && small.floor(30).value.key == 30);
    MIR_CHECK(test, small.floor(0xfffffffe).value.key == 30 && small.floor(0xffffffff).value.key == 0xffffffff);
    Span<const SortedMap<u32, u32>::Entry> four = small.in_order();
    MIR_CHECK(test, four[0].key == 10 && four[1].key == 20 && four[2].key == 30 && four[3].key == 0xffffffff);
    small.destroy();

    // An empty map.
    made = SortedMap<u32, u32>::create(0);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    SortedMap<u32, u32> none = made.value;
    MIR_CHECK(test, none.find(1).status == Status::missing && none.floor(1).status == Status::missing);
    MIR_CHECK(test, none.assign(1, 1) == Status::limit && none.in_order().count == 0);
    none.destroy();
}

// ---- WorkStack -----------------------------------------------------------------

void test_work_stack(Test& test) {
    Result<Arena> made = arena_create(64 * 1024);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    WorkStack<u32> stack = work_stack_in<u32>(arena, 3);
    MIR_CHECK(test, stack.empty() && stack.bound == 3);
    MIR_CHECK(test, stack.push(1) == Status::ok && stack.push(2) == Status::ok && stack.push(3) == Status::ok);
    MIR_CHECK(test, stack.push(4) == Status::limit && stack.count == 3 && !stack.empty());
    Result<u32> top = stack.pop();
    MIR_CHECK(test, top.status == Status::ok && top.value == 3);
    MIR_CHECK(test, stack.push(5) == Status::ok);
    MIR_CHECK(test, stack.pop().value == 5 && stack.pop().value == 2 && stack.pop().value == 1);
    MIR_CHECK(test, stack.pop().status == Status::missing && stack.empty());
    WorkStack<u32> none = work_stack_in<u32>(arena, 0);
    MIR_CHECK(test, none.push(1) == Status::limit && none.pop().status == Status::missing);
    arena.destroy();
}

// ---- Queues --------------------------------------------------------------------

void test_spsc_single_thread(Test& test) {
    Result<Arena> made = arena_create(64 * 1024);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    SpscQueue<u32> queue = spsc_queue_in<u32>(arena, 2);
    MIR_CHECK(test, queue.pop().status == Status::missing);
    bool cycles = true;
    // Many laps, so the indices pass the slots many times.
    for (u32 lap = 0; lap < 100; lap += 1) {
        cycles = cycles && queue.push(lap * 2) == Status::ok && queue.push(lap * 2 + 1) == Status::ok;
        cycles = cycles && queue.push(0) == Status::limit;
        Result<u32> first = queue.pop();
        Result<u32> second = queue.pop();
        cycles = cycles && first.status == Status::ok && first.value == lap * 2;
        cycles = cycles && second.status == Status::ok && second.value == lap * 2 + 1;
        cycles = cycles && queue.pop().status == Status::missing;
    }
    MIR_CHECK(test, cycles);
    arena.destroy();
}

struct SpscProducer {
    SpscQueue<u32>* queue;
    u32 count;
};

void spsc_produce(void* context) {
    SpscProducer& producer = *static_cast<SpscProducer*>(context);
    for (u32 number = 0; number < producer.count; number += 1) {
        while ((*producer.queue).push(number) != Status::ok) {
        }
    }
}

void test_spsc_threads(Test& test) {
    Result<Arena> made = arena_create(64 * 1024);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    SpscQueue<u32> queue = spsc_queue_in<u32>(arena, 1024);
    SpscProducer producer = {&queue, 1000000};
    Result<os::Thread> started = os::thread_start(spsc_produce, &producer, 64 * 1024);
    MIR_CHECK(test, started.status == Status::ok);
    if (started.status != Status::ok) {
        arena.destroy();
        return;
    }
    u32 expected = 0;
    bool in_order = true;
    while (expected < producer.count) {
        Result<u32> number = queue.pop();
        if (number.status != Status::ok) {
            continue;
        }
        in_order = in_order && number.value == expected;
        expected += 1;
    }
    os::Thread thread = started.value;
    MIR_CHECK(test, os::thread_join(thread) == Status::ok);
    MIR_CHECK(test, in_order && queue.pop().status == Status::missing);
    arena.destroy();
}

void test_mpsc_single_thread(Test& test) {
    Result<Arena> made = arena_create(64 * 1024);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    MpscQueue<u32> queue = mpsc_queue_in<u32>(arena, 2);
    MIR_CHECK(test, queue.pop().status == Status::missing);
    bool cycles = true;
    for (u32 lap = 0; lap < 100; lap += 1) {
        cycles = cycles && queue.push(lap * 2) == Status::ok && queue.push(lap * 2 + 1) == Status::ok;
        cycles = cycles && queue.push(0) == Status::limit;
        Result<u32> first = queue.pop();
        cycles = cycles && first.status == Status::ok && first.value == lap * 2;
        cycles = cycles && queue.push(lap * 2 + 2) == Status::ok && queue.push(0) == Status::limit;
        Result<u32> second = queue.pop();
        Result<u32> third = queue.pop();
        cycles = cycles && second.status == Status::ok && second.value == lap * 2 + 1;
        cycles = cycles && third.status == Status::ok && third.value == lap * 2 + 2;
        cycles = cycles && queue.pop().status == Status::missing;
    }
    MIR_CHECK(test, cycles);
    arena.destroy();
}

constexpr u32 mpsc_producers = 4;
constexpr u32 mpsc_numbers = 20000;

// Each number carries its producer in the top byte and its sequence below.
struct MpscProducer {
    MpscQueue<u32>* queue;
    u32 tag;
    u32 limits;   // written by the producer, read after the join
};

void mpsc_produce(void* context) {
    MpscProducer& producer = *static_cast<MpscProducer*>(context);
    for (u32 sequence = 0; sequence < mpsc_numbers; sequence += 1) {
        u32 number = (producer.tag << 24) | sequence;
        while ((*producer.queue).push(number) != Status::ok) {
            producer.limits += 1;
        }
    }
}

void test_mpsc_threads(Test& test) {
    Result<Arena> made = arena_create(64 * 1024);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    // Capacity 2, so producers meet a full queue constantly.
    MpscQueue<u32> queue = mpsc_queue_in<u32>(arena, 2);
    MpscProducer producers[mpsc_producers] = {};
    os::Thread threads[mpsc_producers] = {};
    bool started[mpsc_producers] = {};
    u32 running = 0;
    for (u32 index = 0; index < mpsc_producers; index += 1) {
        producers[index].queue = &queue;
        producers[index].tag = index;
        Result<os::Thread> thread = os::thread_start(mpsc_produce, &producers[index], 64 * 1024);
        started[index] = thread.status == Status::ok;
        if (started[index]) {
            threads[index] = thread.value;
            running += 1;
        }
    }
    MIR_CHECK(test, running == mpsc_producers);
    u32 next[mpsc_producers] = {};
    u32 received = 0;
    bool in_order = true;
    while (received < running * mpsc_numbers) {
        Result<u32> number = queue.pop();
        if (number.status != Status::ok) {
            continue;
        }
        u32 tag = number.value >> 24;
        u32 sequence = number.value & 0xffffff;
        bool known = tag < mpsc_producers && started[tag];
        in_order = in_order && known;
        if (known) {
            in_order = in_order && sequence == next[tag];
            next[tag] = sequence + 1;
        }
        received += 1;
    }
    for (u32 index = 0; index < mpsc_producers; index += 1) {
        if (started[index]) {
            MIR_CHECK(test, os::thread_join(threads[index]) == Status::ok);
            MIR_CHECK(test, next[index] == mpsc_numbers);
        }
    }
    MIR_CHECK(test, in_order && queue.pop().status == Status::missing);
    arena.destroy();
}

const TestCase containers_cases[] = {
    {"containers_cursor", test_cursor},
    {"containers_vector_bounds", test_vector_bounds},
    {"containers_vector_growth", test_vector_growth},
    {"containers_vector_odd_size", test_vector_odd_size},
    {"containers_buffer", test_buffer},
    {"containers_table_integers", test_table_integers},
    {"containers_table_bound", test_table_bound},
    {"containers_table_records", test_table_records},
    {"containers_table_one_bucket", test_table_one_bucket},
    {"containers_interner", test_interner},
    {"containers_interner_bounds", test_interner_bounds},
    {"containers_bits_1", test_bits_1},
    {"containers_bits_63", test_bits_63},
    {"containers_bits_64", test_bits_64},
    {"containers_bits_65", test_bits_65},
    {"containers_bits_1000", test_bits_1000},
    {"containers_sorted_map", test_sorted_map},
    {"containers_work_stack", test_work_stack},
    {"containers_spsc_single_thread", test_spsc_single_thread},
    {"containers_spsc_threads", test_spsc_threads},
    {"containers_mpsc_single_thread", test_mpsc_single_thread},
    {"containers_mpsc_threads", test_mpsc_threads},
};

} // namespace

extern const Span<const TestCase> containers_tests = {containers_cases, sizeof(containers_cases) / sizeof(containers_cases[0])};

} // namespace mir::core
