#pragma once

// MIR.Core module 4, `containers`: the containers every MIR program keeps its
// state in. Every element type is an implicit-lifetime aggregate that is
// trivially copyable: elements are written and moved by byte copy, which
// begins their lifetimes, and no destructor ever runs. A container that hands
// out references mints typed handles (`Id<Tag>`) and is append-only for the
// life of its storage, so a handle it issued names the same element until the
// container is destroyed; readers traverse by cursor.
//
// No container is synchronized except the two queues: each other object is
// used by one thread at a time, the thread of its owner. The ordinary path of
// every hot operation (push, lookup, probe, cursor step) is inline and short;
// growth, rebuilding and failure are out of line.

#include "mir/core/base.hpp"
#include "mir/core/memory.hpp"

namespace mir::core {

// ---- Cursor --------------------------------------------------------------------

// A cursor over the elements present when it was made; it sees no element appended later.
// A plain value owned by its reader, valid while its container lives; any
// thread that may read the container may step it.
template <typename Tag>
struct Cursor {
    u32 next_ordinal;
    u32 end_ordinal;
    // Moves to the next element; false at the end.
    // On true, `out` names the element; on false, `out` is unchanged.
    [[nodiscard]] bool next(Id<Tag>& out);
};

// ---- Buffer --------------------------------------------------------------------

// Fixed capacity in storage the caller or an arena owns; the Buffer does not own it.
// Valid while that storage lives; used by its owner's thread.
template <typename T>
struct Buffer {
    T* data;
    u32 count;
    u32 capacity;
    [[nodiscard]] Status push(const T& value);     // `limit` when full, nothing changed
    [[nodiscard]] Span<T> live() const;            // the `count` live elements
    void clear();                                  // count = 0; storage kept
};
template <typename T> [[nodiscard]] Buffer<T> buffer_over(Span<T> storage);          // capacity = storage.count (at most 2^32 - 1)
template <typename T> [[nodiscard]] Buffer<T> buffer_in(Arena& arena, u32 capacity); // traps as Arena::take

// ---- Vector --------------------------------------------------------------------

// Owns its Range; elements never move. At most `bound` elements, fixed at creation.
// Owned by one owner, which destroys it; used by its owner's thread. A
// reference from `at` stays valid until `destroy`, across every later push.
// Storage is committed in the doubling steps of `memory` (64 KiB to 4 MiB of
// bytes), never beyond bound * sizeof(T) rounded up to a page.
template <typename T, typename Tag>
struct Vector {
    Range range;
    u32 count;
    u32 bound;
    // `limit` if the size is not representable or the system has no such
    // range; nothing is reserved on failure. A zero bound reserves nothing.
    [[nodiscard]] static Result<Vector> create(u32 bound);     // reserves bound * sizeof(T), checked; commits nothing
    // `value` may be an element of this Vector: elements never move.
    [[nodiscard]] Result<Id<Tag>> push(const T& value);        // `limit` at the bound; traps if the system cannot commit
    [[nodiscard]] T& at(Id<Tag> id);                            // unchecked: an Id of this Vector is valid by construction
    [[nodiscard]] const T& at(Id<Tag> id) const;
    [[nodiscard]] Cursor<Tag> cursor() const;
    // Releases the range (trapping with Fault::system if the system refuses)
    // and zeroes the record; every reference into it ends.
    void destroy();
};

// ---- Table ---------------------------------------------------------------------

// The default keying: table_hash over the key's object bytes and byte equality. Correct only for
// key types with no padding bytes and one representation per value (integers, Ids, records of
// those laid out without padding); a key type that is not must be given its own keying.
// An 8-byte key is hashed as table_hash_u64 of its little-endian value, which
// is the same value as table_hash over its bytes.
template <typename K>
struct KeyBytes {
    [[nodiscard]] static u64 hash(const K& key);
    [[nodiscard]] static bool equal(const K& a, const K& b);
};

// Entries in insertion order, found through an open-addressing index with
// linear probing at a load of at most 7/8. Owned by one owner, which destroys
// it; used by its owner's thread.
//
// The index Range holds the slots, `index_slots` u32 words, followed by one
// u32 per entry: the low 32 bits of the entry's hash, by ordinal. A probe
// starts at that tag & (index_slots - 1) and steps by one; it loads the slot,
// stops at 0, loads the entry's tag, and loads the entry and compares keys
// through `Keying::equal` only when the tags agree: one load per empty slot,
// two per occupied slot that differs, three per candidate. The index starts at
// 16 slots and doubles when (live + dead) * 8 > slots * 7; doubling moves the
// tags past the new slots and rebuilds the slots from the tags of the live
// entries in one pass. The Range is reserved at creation for the largest index
// the bound can need, so neither the entries nor the index ever move.
template <typename K, typename V, typename Tag, typename Keying = KeyBytes<K>>
struct Table {
    struct Entry { K key; V value; u32 live; };   // live: 1, or 0 once removed
    Vector<Entry, Tag> entries;                    // insertion order
    Range index;                                   // u32 slots: 0 empty, otherwise entry ordinal + 1
    u32 index_slots;                               // a power of two; live + dead entries <= 7/8 of it
    u32 live_count;
    // At most 7/8 of 2^31 entries (`limit` above that, or when the system has
    // no such ranges); nothing is reserved on failure.
    [[nodiscard]] static Result<Table> create(u32 entry_bound);
    // Inserts a new key; if the key is live already, returns its Id with `exists` and changes nothing.
    // `limit` at the entry bound.
    // `exists` takes precedence over `limit`. A key removed earlier is a new
    // key: it gets a new Id at the end. Traps if the system cannot commit.
    [[nodiscard]] Result<Id<Tag>> insert(const K& key, const V& value);
    [[nodiscard]] Result<Id<Tag>> find(const K& key) const;   // `missing` if absent or removed
    [[nodiscard]] const K& key(Id<Tag> id) const;
    [[nodiscard]] V& value(Id<Tag> id);
    [[nodiscard]] const V& value(Id<Tag> id) const;
    // Removing an entry already removed changes nothing.
    void remove(Id<Tag> id);                                  // marks dead; order of the rest unchanged
    [[nodiscard]] Cursor<Tag> cursor() const;                 // insertion order; the caller skips entries whose live is 0 through `is_live`
    [[nodiscard]] bool is_live(Id<Tag> id) const;
    // Releases both ranges (trapping with Fault::system if the system
    // refuses) and zeroes the record.
    void destroy();
};

// ---- Interner ------------------------------------------------------------------

// Byte strings to handles in first-interned order. The bytes of all strings are stored contiguously;
// a returned text stays valid for the life of the Interner.
// Owned by one owner, which destroys it; used by its owner's thread. The
// index is Table's, over the records, whose `hash_low` is the low 32 bits of
// the text's table_hash; the index Range holds only the slots.
template <typename Tag>
struct Interner {
    struct Record { u64 offset; u32 length; u32 hash_low; };
    Vector<Record, Tag> records;
    Range bytes;           // committed on demand, never moves
    u64 byte_count;
    u64 byte_bound;
    Range index;
    u32 index_slots;
    // At most 7/8 of 2^31 symbols; `limit` above that or when the system has
    // no such ranges; nothing is reserved on failure.
    [[nodiscard]] static Result<Interner> create(u32 symbol_bound, u64 byte_bound);
    // `text` may be a text of this Interner. A text longer than 2^32 - 1 bytes
    // is `limit`. On `limit` nothing changes. Traps if the system cannot commit.
    [[nodiscard]] Result<Id<Tag>> intern(Bytes text);       // existing handle with `ok` if present; `limit` at either bound
    [[nodiscard]] Result<Id<Tag>> find(Bytes text) const;   // `missing` if never interned
    [[nodiscard]] Bytes text(Id<Tag> id) const;
    [[nodiscard]] Cursor<Tag> cursor() const;
    // Releases the three ranges (trapping with Fault::system if the system
    // refuses) and zeroes the record; every text ends with it.
    void destroy();
};

// ---- Bits ----------------------------------------------------------------------

// A fixed set of `bit_count` bits over words the caller or an arena owns.
// Bit i is bit (i % 64) of word i / 64; the bits of the last word at and
// above bit_count are always zero. Valid while the words live; used by their
// owner's thread. A bit at or beyond bit_count traps with Fault::invariant.
struct Bits {
    u64* words;
    u32 word_count;
    u32 bit_count;
    void set(u32 bit);
    void clear(u32 bit);
    [[nodiscard]] bool test(u32 bit) const;
    // The first set bit at or after `from`, or bit_count.
    [[nodiscard]] u32 find_next_set(u32 from) const;
    // In place, with `other` of the same bit_count (trap otherwise); `other` may be `*this`.
    void and_with(const Bits& other);
    void or_with(const Bits& other);
    void and_not(const Bits& other);
    void clear_all();
};
[[nodiscard]] Bits bits_in(Arena& arena, u32 bit_count);   // all clear
// Traps as Arena::take.

// ---- SortedMap -----------------------------------------------------------------

// The default ordering for SortedMap: operator< on K.
template <typename K>
struct KeyLess {
    [[nodiscard]] static bool less(const K& a, const K& b);
};

// Keys in ascending order in a Vector; no handles (insertion shifts later entries).
// `Order::less` is a strict weak order; keys neither less than the other are
// the same key. Owned by one owner, which destroys it; used by its owner's
// thread. Lookups are branch-free lower and upper bounds; an insertion moves
// the later entries by one by byte copy.
template <typename K, typename V, typename Order = KeyLess<K>>
struct SortedMap {
    struct Entry { K key; V value; };
    struct Tag {};
    Vector<Entry, Tag> entries;
    // As Vector::create.
    [[nodiscard]] static Result<SortedMap> create(u32 bound);
    // Inserts or replaces; `limit` at the bound.
    // Replacing succeeds at the bound. On `limit` nothing changes. Traps if
    // the system cannot commit.
    [[nodiscard]] Status assign(const K& key, const V& value);
    [[nodiscard]] Result<V> find(const K& key) const;        // `missing` if absent
    // The entry with the greatest key <= `key`; `missing` if none.
    [[nodiscard]] Result<Entry> floor(const K& key) const;
    [[nodiscard]] Span<const Entry> in_order() const;         // read-only, ascending; valid until the next assign
    // Releases the range (trapping with Fault::system if the system refuses)
    // and zeroes the record.
    void destroy();
};

// ---- WorkStack -----------------------------------------------------------------

// The explicit stack of every traversal in MIR that would otherwise recurse.
// Its `bound` storage is owned by the caller or an arena; used by its owner's
// thread.
template <typename T>
struct WorkStack {
    T* data;
    u32 count;
    u32 bound;
    [[nodiscard]] Status push(const T& value);   // `limit` at the bound, nothing changed
    [[nodiscard]] Result<T> pop();               // `missing` when empty
    [[nodiscard]] bool empty() const;
};
template <typename T> [[nodiscard]] WorkStack<T> work_stack_in(Arena& arena, u32 bound);
// Traps as Arena::take.

// ---- Queues --------------------------------------------------------------------

// Bounded rings in arena storage. Capacity a power of two (trap otherwise). The producer and the
// consumer indices live on separate 64-byte lines.
// Capacity is at most 2^31. The ring's storage is the arena's; the queue
// record is shared by its threads by address (a copy is a different queue's
// indices over the same slots) and lives as long as they use it. The indices
// count pushes and pops modulo 2^32.
template <typename T>
struct SpscQueue {
    T* slots;
    u32 mask;
    alignas(64) Atomic<u32> head;   // written by the consumer
    alignas(64) Atomic<u32> tail;   // written by the producer
    [[nodiscard]] Status push(const T& value);   // producer only; `limit` when full
    [[nodiscard]] Result<T> pop();               // consumer only; `missing` when empty
};
template <typename T> [[nodiscard]] SpscQueue<T> spsc_queue_in(Arena& arena, u32 capacity);

// Bounded; each slot carries a sequence number (Vyukov's bounded queue restricted to one consumer).
// A producer never waits for another thread: a full queue is `limit` at once.
// Capacity is at most 2^31. Ownership and sharing as SpscQueue. Slot p mod
// capacity holds sequence p when free for the push of number p, p + 1 once
// that push is published, and p + capacity once popped. A push claimed but not
// yet published makes the queue look full to the push a lap later and empty
// to the consumer; neither waits.
template <typename T>
struct MpscQueue {
    struct Slot { Atomic<u32> sequence; T value; };
    Slot* slots;
    u32 mask;
    alignas(64) Atomic<u32> tail;   // claimed by producers
    alignas(64) u32 head;           // the consumer's own
    [[nodiscard]] Status push(const T& value);   // any thread; `limit` when full
    [[nodiscard]] Result<T> pop();               // the consumer only; `missing` when empty or the next slot is not yet published
};
template <typename T> [[nodiscard]] MpscQueue<T> mpsc_queue_in(Arena& arena, u32 capacity);

// ---- Out-of-line helpers (containers.cpp) --------------------------------------

namespace containers_internal {

// An index starts at this many slots.
inline constexpr u32 index_first_slots = 16;

// The most entries an index of at most 2^31 slots holds at a load of 7/8.
inline constexpr u32 index_entry_limit = 1879048192;

// Commits `range` so that at least `needed` bytes are committed: the larger
// of the shortfall and the next step (64 KiB, then the committed size plus
// 64 KiB, at most 4 MiB), never beyond `limit_bytes` (needed <= limit_bytes
// <= range.reserved). Nothing when already committed. Traps with Fault::memory
// when the system cannot commit.
void range_grow(Range& range, usize needed, usize limit_bytes);

// The smallest power of two of at least index_first_slots slots that holds
// `entry_bound` entries at a load of 7/8; entry_bound <= index_entry_limit.
[[nodiscard]] u32 index_slots_for(u32 entry_bound);

// Reserves an index of `max_words` u32 words and commits the first
// index_first_slots slots (zero). `limit` as range_reserve.
[[nodiscard]] Result<Range> index_reserve(usize max_words);

// Zeroes `slot_count` slots and places every entry ordinal below
// `entry_count` at the first empty slot from its tag & (slot_count - 1). The
// tag of ordinal o is the u32 at hash_words + o * hash_stride; when
// `live_words` is not null, the ordinal is placed only if the u32 at
// live_words + o * live_stride is not zero. The placed entries number fewer
// than slot_count.
void index_rebuild(u32* slots, u32 slot_count, const u8* hash_words, usize hash_stride, const u8* live_words, usize live_stride, u32 entry_count);

// The first empty slot at or after tag & mask, stepping by one.
[[nodiscard]] u32 index_first_empty(const u32* slots, u32 mask, u32 tag);

// The out-of-line part of Table::insert: grows the index when one more entry
// would exceed 7/8 of it, commits room for one more tag, and returns the slot
// for `tag`.
template <typename K, typename V, typename Tag, typename Keying>
__attribute__((noinline)) u32 table_make_room(Table<K, V, Tag, Keying>& table, u32 tag) {
    using Entry = typename Table<K, V, Tag, Keying>::Entry;
    u32 count = table.entries.count;
    u32 total = count + 1;
    u32 old_slots = table.index_slots;
    bool crowded = static_cast<u64>(total) * 8 > static_cast<u64>(old_slots) * 7;
    u32 slot_count = old_slots;
    if (crowded) {
        slot_count = old_slots * 2;
    }
    usize needed = (static_cast<usize>(slot_count) + total) * sizeof(u32);
    range_grow(table.index, needed, table.index.reserved);
    u32* slots = reinterpret_cast<u32*>(table.index.base);
    if (crowded) {
        // The tags move from after the old slots to after the new ones; the
        // ranges may overlap.
        usize tag_bytes = static_cast<usize>(count) * sizeof(u32);
        MutableBytes moved = {reinterpret_cast<u8*>(slots + slot_count), tag_bytes};
        Bytes tags = {reinterpret_cast<const u8*>(slots + old_slots), tag_bytes};
        move_bytes(moved, tags);
        const u8* live_words = nullptr;
        if (count != 0) {
            Id<Tag> first = {0};
            live_words = reinterpret_cast<const u8*>(&table.entries.at(first).live);
        }
        index_rebuild(slots, slot_count, reinterpret_cast<const u8*>(slots + slot_count), sizeof(u32), live_words, sizeof(Entry), count);
        table.index_slots = slot_count;
    }
    return index_first_empty(slots, slot_count - 1, tag);
}

// The out-of-line part of Interner::intern: grows the index when one more
// record would exceed 7/8 of it and returns the slot for `tag`.
template <typename Tag>
__attribute__((noinline)) u32 interner_make_room(Interner<Tag>& interner, u32 tag) {
    using Record = typename Interner<Tag>::Record;
    u32 count = interner.records.count;
    u32 slot_count = interner.index_slots * 2;
    usize needed = static_cast<usize>(slot_count) * sizeof(u32);
    range_grow(interner.index, needed, interner.index.reserved);
    u32* slots = reinterpret_cast<u32*>(interner.index.base);
    const u8* hash_words = nullptr;
    if (count != 0) {
        Id<Tag> first = {0};
        hash_words = reinterpret_cast<const u8*>(&interner.records.at(first).hash_low);
    }
    index_rebuild(slots, slot_count, hash_words, sizeof(Record), nullptr, 0, count);
    interner.index_slots = slot_count;
    return index_first_empty(slots, slot_count - 1, tag);
}

} // namespace containers_internal

// ---- Definitions: Cursor, Buffer -----------------------------------------------

template <typename Tag>
bool Cursor<Tag>::next(Id<Tag>& out) {
    if (next_ordinal == end_ordinal) {
        return false;
    }
    out.ordinal = next_ordinal;
    next_ordinal += 1;
    return true;
}

template <typename T>
Status Buffer<T>::push(const T& value) {
    if (count == capacity) {
        return Status::limit;
    }
    __builtin_memcpy(data + count, &value, sizeof(T));
    count += 1;
    return Status::ok;
}

template <typename T>
Span<T> Buffer<T>::live() const {
    Span<T> elements = {data, count};
    return elements;
}

template <typename T>
void Buffer<T>::clear() {
    count = 0;
}

template <typename T>
Buffer<T> buffer_over(Span<T> storage) {
    require(storage.count <= 0xffffffff, MIR_SITE);
    Buffer<T> buffer = {storage.data, 0, static_cast<u32>(storage.count)};
    return buffer;
}

template <typename T>
Buffer<T> buffer_in(Arena& arena, u32 capacity) {
    T* data = arena.take_array<T>(capacity);
    Buffer<T> buffer = {data, 0, capacity};
    return buffer;
}

// ---- Definitions: Vector -------------------------------------------------------

template <typename T, typename Tag>
Result<Vector<T, Tag>> Vector<T, Tag>::create(u32 bound) {
    Vector<T, Tag> vector = {{nullptr, 0, 0}, 0, bound};
    if (bound == 0) {
        return success(vector);
    }
    Result<usize> bytes = mul(static_cast<usize>(bound), static_cast<usize>(sizeof(T)));
    if (bytes.status != Status::ok) {
        return failure<Vector<T, Tag>>(Status::limit);
    }
    Result<Range> range = range_reserve(bytes.value);
    if (range.status != Status::ok) {
        return failure<Vector<T, Tag>>(range.status);
    }
    vector.range = range.value;
    return success(vector);
}

// One compare with the bound, one with the committed bytes, one store and one
// increment; the commit is out of line.
template <typename T, typename Tag>
Result<Id<Tag>> Vector<T, Tag>::push(const T& value) {
    if (count == bound) {
        return failure<Id<Tag>>(Status::limit);
    }
    usize end = (static_cast<usize>(count) + 1) * sizeof(T);
    if (__builtin_expect(end > range.committed, 0)) {
        containers_internal::range_grow(range, end, static_cast<usize>(bound) * sizeof(T));
    }
    T* elements = reinterpret_cast<T*>(range.base);
    __builtin_memcpy(elements + count, &value, sizeof(T));
    Id<Tag> id = {count};
    count += 1;
    return success(id);
}

template <typename T, typename Tag>
T& Vector<T, Tag>::at(Id<Tag> id) {
    T* elements = reinterpret_cast<T*>(range.base);
    return elements[id.ordinal];
}

template <typename T, typename Tag>
const T& Vector<T, Tag>::at(Id<Tag> id) const {
    const T* elements = reinterpret_cast<const T*>(range.base);
    return elements[id.ordinal];
}

template <typename T, typename Tag>
Cursor<Tag> Vector<T, Tag>::cursor() const {
    Cursor<Tag> all = {0, count};
    return all;
}

template <typename T, typename Tag>
void Vector<T, Tag>::destroy() {
    range.release();
    count = 0;
    bound = 0;
}

// ---- Definitions: KeyBytes, Table ----------------------------------------------

template <typename K>
u64 KeyBytes<K>::hash(const K& key) {
    const u8* at = reinterpret_cast<const u8*>(&key);
    if constexpr (sizeof(K) == 8) {
        return table_hash_u64(load_le64(at));
    } else {
        Bytes bytes = {at, sizeof(K)};
        return table_hash(bytes);
    }
}

template <typename K>
bool KeyBytes<K>::equal(const K& a, const K& b) {
    Bytes a_bytes = {reinterpret_cast<const u8*>(&a), sizeof(K)};
    Bytes b_bytes = {reinterpret_cast<const u8*>(&b), sizeof(K)};
    return ::mir::core::equal(a_bytes, b_bytes);
}

template <typename K, typename V, typename Tag, typename Keying>
Result<Table<K, V, Tag, Keying>> Table<K, V, Tag, Keying>::create(u32 entry_bound) {
    if (entry_bound > containers_internal::index_entry_limit) {
        return failure<Table<K, V, Tag, Keying>>(Status::limit);
    }
    Result<Vector<Entry, Tag>> entries_made = Vector<Entry, Tag>::create(entry_bound);
    if (entries_made.status != Status::ok) {
        return failure<Table<K, V, Tag, Keying>>(entries_made.status);
    }
    u32 max_slots = containers_internal::index_slots_for(entry_bound);
    usize max_words = static_cast<usize>(max_slots) + entry_bound;
    Result<Range> index_made = containers_internal::index_reserve(max_words);
    if (index_made.status != Status::ok) {
        entries_made.value.destroy();
        return failure<Table<K, V, Tag, Keying>>(index_made.status);
    }
    Table<K, V, Tag, Keying> table = {entries_made.value, index_made.value, containers_internal::index_first_slots, 0};
    return success(table);
}

template <typename K, typename V, typename Tag, typename Keying>
Result<Id<Tag>> Table<K, V, Tag, Keying>::insert(const K& key, const V& value) {
    u32 tag = static_cast<u32>(Keying::hash(key));
    u32* slots = reinterpret_cast<u32*>(index.base);
    const u32* tags = slots + index_slots;
    u32 mask = index_slots - 1;
    u32 position = tag & mask;
    u32 slot = slots[position];
    while (slot != 0) {
        u32 ordinal = slot - 1;
        if (tags[ordinal] == tag) {
            Id<Tag> id = {ordinal};
            const Entry& entry = entries.at(id);
            if (entry.live != 0 && Keying::equal(entry.key, key)) {
                return failure(Status::exists, id);
            }
        }
        position = (position + 1) & mask;
        slot = slots[position];
    }
    if (entries.count == entries.bound) {
        return failure<Id<Tag>>(Status::limit);
    }
    u32 total = entries.count + 1;
    bool crowded = static_cast<u64>(total) * 8 > static_cast<u64>(index_slots) * 7;
    usize tag_end = (static_cast<usize>(index_slots) + total) * sizeof(u32);
    if (__builtin_expect(crowded || tag_end > index.committed, 0)) {
        position = containers_internal::table_make_room(*this, tag);
    }
    Entry entry = {key, value, 1};
    Result<Id<Tag>> pushed = entries.push(entry);
    require(pushed.status == Status::ok, MIR_SITE);
    u32* tag_words = slots + index_slots;
    tag_words[pushed.value.ordinal] = tag;
    slots[position] = pushed.value.ordinal + 1;
    live_count += 1;
    return pushed;
}

template <typename K, typename V, typename Tag, typename Keying>
Result<Id<Tag>> Table<K, V, Tag, Keying>::find(const K& key) const {
    u32 tag = static_cast<u32>(Keying::hash(key));
    const u32* slots = reinterpret_cast<const u32*>(index.base);
    const u32* tags = slots + index_slots;
    u32 mask = index_slots - 1;
    u32 position = tag & mask;
    u32 slot = slots[position];
    while (slot != 0) {
        u32 ordinal = slot - 1;
        if (tags[ordinal] == tag) {
            Id<Tag> id = {ordinal};
            const Entry& entry = entries.at(id);
            if (entry.live != 0 && Keying::equal(entry.key, key)) {
                return success(id);
            }
        }
        position = (position + 1) & mask;
        slot = slots[position];
    }
    return failure<Id<Tag>>(Status::missing);
}

template <typename K, typename V, typename Tag, typename Keying>
const K& Table<K, V, Tag, Keying>::key(Id<Tag> id) const {
    return entries.at(id).key;
}

template <typename K, typename V, typename Tag, typename Keying>
V& Table<K, V, Tag, Keying>::value(Id<Tag> id) {
    return entries.at(id).value;
}

template <typename K, typename V, typename Tag, typename Keying>
const V& Table<K, V, Tag, Keying>::value(Id<Tag> id) const {
    return entries.at(id).value;
}

template <typename K, typename V, typename Tag, typename Keying>
void Table<K, V, Tag, Keying>::remove(Id<Tag> id) {
    Entry& entry = entries.at(id);
    if (entry.live == 0) {
        return;
    }
    entry.live = 0;
    live_count -= 1;
}

template <typename K, typename V, typename Tag, typename Keying>
Cursor<Tag> Table<K, V, Tag, Keying>::cursor() const {
    return entries.cursor();
}

template <typename K, typename V, typename Tag, typename Keying>
bool Table<K, V, Tag, Keying>::is_live(Id<Tag> id) const {
    return entries.at(id).live != 0;
}

template <typename K, typename V, typename Tag, typename Keying>
void Table<K, V, Tag, Keying>::destroy() {
    entries.destroy();
    index.release();
    index_slots = 0;
    live_count = 0;
}

// ---- Definitions: Interner -----------------------------------------------------

template <typename Tag>
Result<Interner<Tag>> Interner<Tag>::create(u32 symbol_bound, u64 byte_bound) {
    if (symbol_bound > containers_internal::index_entry_limit) {
        return failure<Interner<Tag>>(Status::limit);
    }
    Result<Vector<Record, Tag>> records_made = Vector<Record, Tag>::create(symbol_bound);
    if (records_made.status != Status::ok) {
        return failure<Interner<Tag>>(records_made.status);
    }
    Range text_range = {nullptr, 0, 0};
    if (byte_bound != 0) {
        Result<Range> text_made = range_reserve(static_cast<usize>(byte_bound));
        if (text_made.status != Status::ok) {
            records_made.value.destroy();
            return failure<Interner<Tag>>(text_made.status);
        }
        text_range = text_made.value;
    }
    u32 max_slots = containers_internal::index_slots_for(symbol_bound);
    Result<Range> index_made = containers_internal::index_reserve(max_slots);
    if (index_made.status != Status::ok) {
        records_made.value.destroy();
        text_range.release();
        return failure<Interner<Tag>>(index_made.status);
    }
    Interner<Tag> interner = {records_made.value, text_range, 0, byte_bound, index_made.value, containers_internal::index_first_slots};
    return success(interner);
}

template <typename Tag>
Result<Id<Tag>> Interner<Tag>::intern(Bytes text) {
    u32 tag = static_cast<u32>(table_hash(text));
    u32* slots = reinterpret_cast<u32*>(index.base);
    u32 mask = index_slots - 1;
    u32 position = tag & mask;
    u32 slot = slots[position];
    while (slot != 0) {
        Id<Tag> id = {slot - 1};
        const Record& record = records.at(id);
        if (record.hash_low == tag) {
            Bytes stored = {bytes.base + record.offset, record.length};
            if (equal(stored, text)) {
                return success(id);
            }
        }
        position = (position + 1) & mask;
        slot = slots[position];
    }
    if (records.count == records.bound || text.count > 0xffffffff) {
        return failure<Id<Tag>>(Status::limit);
    }
    Result<u64> end = add(byte_count, static_cast<u64>(text.count));
    if (end.status != Status::ok || end.value > byte_bound) {
        return failure<Id<Tag>>(Status::limit);
    }
    u32 total = records.count + 1;
    if (__builtin_expect(static_cast<u64>(total) * 8 > static_cast<u64>(index_slots) * 7, 0)) {
        position = containers_internal::interner_make_room(*this, tag);
    }
    usize text_end = static_cast<usize>(end.value);
    if (__builtin_expect(text_end > bytes.committed, 0)) {
        containers_internal::range_grow(bytes, text_end, bytes.reserved);
    }
    // `text` lies before byte_count in this Interner's bytes or outside them,
    // so it is disjoint from the destination.
    MutableBytes destination = {bytes.base + byte_count, text.count};
    copy(destination, text);
    Record record = {byte_count, static_cast<u32>(text.count), tag};
    Result<Id<Tag>> pushed = records.push(record);
    require(pushed.status == Status::ok, MIR_SITE);
    slots[position] = pushed.value.ordinal + 1;
    byte_count = end.value;
    return pushed;
}

template <typename Tag>
Result<Id<Tag>> Interner<Tag>::find(Bytes text) const {
    u32 tag = static_cast<u32>(table_hash(text));
    const u32* slots = reinterpret_cast<const u32*>(index.base);
    u32 mask = index_slots - 1;
    u32 position = tag & mask;
    u32 slot = slots[position];
    while (slot != 0) {
        Id<Tag> id = {slot - 1};
        const Record& record = records.at(id);
        if (record.hash_low == tag) {
            Bytes stored = {bytes.base + record.offset, record.length};
            if (equal(stored, text)) {
                return success(id);
            }
        }
        position = (position + 1) & mask;
        slot = slots[position];
    }
    return failure<Id<Tag>>(Status::missing);
}

template <typename Tag>
Bytes Interner<Tag>::text(Id<Tag> id) const {
    const Record& record = records.at(id);
    Bytes stored = {bytes.base + record.offset, record.length};
    return stored;
}

template <typename Tag>
Cursor<Tag> Interner<Tag>::cursor() const {
    return records.cursor();
}

template <typename Tag>
void Interner<Tag>::destroy() {
    records.destroy();
    bytes.release();
    index.release();
    byte_count = 0;
    byte_bound = 0;
    index_slots = 0;
}

// ---- Definitions: SortedMap ----------------------------------------------------

template <typename K>
bool KeyLess<K>::less(const K& a, const K& b) {
    return a < b;
}

namespace containers_internal {

// The first position whose key is not less than `key` (lower) or is greater
// than `key` (upper), in [0, count]. Branch-free: the search interval
// [low, low + length] always holds the answer; each step halves the length
// and advances `low` by the comparison result times the upper part's length,
// as arithmetic. Reads only positions below count.
template <typename Entry, typename K, typename Order>
[[nodiscard]] usize sorted_lower_bound(const Entry* entries, usize count, const K& key) {
    usize low = 0;
    usize length = count;
    while (length > 0) {
        usize half = length >> 1;
        usize below = static_cast<usize>(Order::less(entries[low + half].key, key));
        low += below * (length - half);
        length = half;
    }
    return low;
}

template <typename Entry, typename K, typename Order>
[[nodiscard]] usize sorted_upper_bound(const Entry* entries, usize count, const K& key) {
    usize low = 0;
    usize length = count;
    while (length > 0) {
        usize half = length >> 1;
        usize not_above = static_cast<usize>(!Order::less(key, entries[low + half].key));
        low += not_above * (length - half);
        length = half;
    }
    return low;
}

} // namespace containers_internal

template <typename K, typename V, typename Order>
Result<SortedMap<K, V, Order>> SortedMap<K, V, Order>::create(u32 bound) {
    Result<Vector<Entry, Tag>> made = Vector<Entry, Tag>::create(bound);
    if (made.status != Status::ok) {
        return failure<SortedMap<K, V, Order>>(made.status);
    }
    SortedMap<K, V, Order> map = {made.value};
    return success(map);
}

template <typename K, typename V, typename Order>
Status SortedMap<K, V, Order>::assign(const K& key, const V& value) {
    Entry* data = reinterpret_cast<Entry*>(entries.range.base);
    usize count = entries.count;
    usize position = containers_internal::sorted_lower_bound<Entry, K, Order>(data, count, key);
    if (position < count && !Order::less(key, data[position].key)) {
        __builtin_memcpy(&data[position].value, &value, sizeof(V));
        return Status::ok;
    }
    Entry entry = {key, value};
    Result<Id<Tag>> pushed = entries.push(entry);
    if (pushed.status != Status::ok) {
        return pushed.status;
    }
    if (position < count) {
        // The entries from `position` move up by one, over the copy just
        // pushed at the end; then the new entry takes `position`.
        usize moved_bytes = (count - position) * sizeof(Entry);
        MutableBytes destination = {reinterpret_cast<u8*>(data + position + 1), moved_bytes};
        Bytes source = {reinterpret_cast<const u8*>(data + position), moved_bytes};
        move_bytes(destination, source);
        __builtin_memcpy(data + position, &entry, sizeof(Entry));
    }
    return Status::ok;
}

template <typename K, typename V, typename Order>
Result<V> SortedMap<K, V, Order>::find(const K& key) const {
    const Entry* data = reinterpret_cast<const Entry*>(entries.range.base);
    usize count = entries.count;
    usize position = containers_internal::sorted_lower_bound<Entry, K, Order>(data, count, key);
    if (position < count && !Order::less(key, data[position].key)) {
        return success(data[position].value);
    }
    return failure<V>(Status::missing);
}

template <typename K, typename V, typename Order>
Result<typename SortedMap<K, V, Order>::Entry> SortedMap<K, V, Order>::floor(const K& key) const {
    const Entry* data = reinterpret_cast<const Entry*>(entries.range.base);
    usize count = entries.count;
    usize above = containers_internal::sorted_upper_bound<Entry, K, Order>(data, count, key);
    if (above == 0) {
        return failure<Entry>(Status::missing);
    }
    return success(data[above - 1]);
}

template <typename K, typename V, typename Order>
Span<const typename SortedMap<K, V, Order>::Entry> SortedMap<K, V, Order>::in_order() const {
    const Entry* data = reinterpret_cast<const Entry*>(entries.range.base);
    Span<const Entry> ascending = {data, entries.count};
    return ascending;
}

template <typename K, typename V, typename Order>
void SortedMap<K, V, Order>::destroy() {
    entries.destroy();
}

// ---- Definitions: WorkStack ----------------------------------------------------

template <typename T>
Status WorkStack<T>::push(const T& value) {
    if (count == bound) {
        return Status::limit;
    }
    __builtin_memcpy(data + count, &value, sizeof(T));
    count += 1;
    return Status::ok;
}

template <typename T>
Result<T> WorkStack<T>::pop() {
    if (count == 0) {
        return failure<T>(Status::missing);
    }
    count -= 1;
    T value = {};
    __builtin_memcpy(&value, data + count, sizeof(T));
    return success(value);
}

template <typename T>
bool WorkStack<T>::empty() const {
    return count == 0;
}

template <typename T>
WorkStack<T> work_stack_in(Arena& arena, u32 bound) {
    T* data = arena.take_array<T>(bound);
    WorkStack<T> stack = {data, 0, bound};
    return stack;
}

// ---- Definitions: SpscQueue ----------------------------------------------------

// The producer owns `tail` and reads `head` with acquire, so a slot it reuses
// has been read by the consumer; it publishes a slot by storing `tail` with
// release. The consumer mirrors it.
template <typename T>
Status SpscQueue<T>::push(const T& value) {
    u32 position = tail.load(MemoryOrder::relaxed);
    u32 consumed = head.load(MemoryOrder::acquire);
    if (position - consumed > mask) {
        return Status::limit;
    }
    __builtin_memcpy(slots + (position & mask), &value, sizeof(T));
    tail.store(position + 1, MemoryOrder::release);
    return Status::ok;
}

template <typename T>
Result<T> SpscQueue<T>::pop() {
    u32 position = head.load(MemoryOrder::relaxed);
    u32 produced = tail.load(MemoryOrder::acquire);
    if (position == produced) {
        return failure<T>(Status::missing);
    }
    T value = {};
    __builtin_memcpy(&value, slots + (position & mask), sizeof(T));
    head.store(position + 1, MemoryOrder::release);
    return success(value);
}

template <typename T>
SpscQueue<T> spsc_queue_in(Arena& arena, u32 capacity) {
    require(is_power_of_two(capacity) && capacity <= 0x80000000u, MIR_SITE);
    T* slots = arena.take_array<T>(capacity);
    SpscQueue<T> queue = {slots, capacity - 1, {0}, {0}};
    return queue;
}

// ---- Definitions: MpscQueue ----------------------------------------------------

// The base's compare-exchange is the strong form; a weak one would only add
// spurious failures to the same retry.
template <typename T>
Status MpscQueue<T>::push(const T& value) {
    u32 position = tail.load(MemoryOrder::relaxed);
    for (;;) {
        Slot& slot = slots[position & mask];
        u32 sequence = slot.sequence.load(MemoryOrder::acquire);
        i32 difference = static_cast<i32>(sequence - position);
        if (difference == 0) {
            // On failure `position` receives the current tail.
            if (tail.compare_exchange(position, position + 1, MemoryOrder::relaxed, MemoryOrder::relaxed)) {
                __builtin_memcpy(&slot.value, &value, sizeof(T));
                slot.sequence.store(position + 1, MemoryOrder::release);
                return Status::ok;
            }
        } else if (difference < 0) {
            return Status::limit;
        } else {
            position = tail.load(MemoryOrder::relaxed);
        }
    }
}

template <typename T>
Result<T> MpscQueue<T>::pop() {
    Slot& slot = slots[head & mask];
    u32 sequence = slot.sequence.load(MemoryOrder::acquire);
    if (sequence != head + 1) {
        return failure<T>(Status::missing);
    }
    T value = {};
    __builtin_memcpy(&value, &slot.value, sizeof(T));
    slot.sequence.store(head + mask + 1, MemoryOrder::release);
    head += 1;
    return success(value);
}

template <typename T>
MpscQueue<T> mpsc_queue_in(Arena& arena, u32 capacity) {
    using Slot = typename MpscQueue<T>::Slot;
    require(is_power_of_two(capacity) && capacity <= 0x80000000u, MIR_SITE);
    Slot* slots = arena.take_array<Slot>(capacity);
    for (u32 index = 0; index < capacity; index += 1) {
        Slot initial = {};
        initial.sequence.raw = index;
        __builtin_memcpy(slots + index, &initial, sizeof(Slot));
    }
    MpscQueue<T> queue = {slots, capacity - 1, {0}, 0};
    return queue;
}

} // namespace mir::core
