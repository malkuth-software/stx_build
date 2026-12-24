#pragma once

// MIR.Core module 3, `memory`: the only storage of MIR. A Range is reserved
// address space committed on demand; an Arena hands out storage from a Range
// by bumping an offset and gives it back only by rewinding; a PagePool and a
// BlockPool hand out fixed-size pieces and take them back on a free list
// threaded through the freed storage itself. There is no general allocation
// and no general free anywhere in MIR.
//
// Every object here is a plain record owned by one owner and used by one
// thread at a time; none is synchronized (a PagePool or BlockPool shared by
// workers is used through the locked variants in `thread`).
//
// Ranges are carved (amendment core-9): `range_reserve` hands out a sub-span
// of one of a few large process-wide reservations, one per size class, so
// that a Range costs no kernel mapping of its own and ten thousand of them do
// not exhaust the kernel's mapping limit; commit and decommit change only page
// state, and neighbouring sub-spans with equal protection merge into one
// mapping. The process reservations are made on first use, under a word
// lock of their own, and live until the process ends. Storage handed out is borrowed from
// the object's Range and lives until it is rewound past, given back, or the
// object is destroyed. Reservation bounds are rounded up to a multiple of
// 16 KiB, the largest page of the supported systems, so that every bound, and
// so every `limit`, is the same on every host. Under the sanitized test build
// (MIR_SANITIZE) bytes not handed out are poisoned; outside it the poisoning
// is no code.

#include "mir/core/base.hpp"

namespace mir::core {

inline constexpr usize arena_first_step = 64 * 1024;
inline constexpr usize arena_last_step = 4 * 1024 * 1024;
inline constexpr usize arena_hysteresis = 1024 * 1024;
inline constexpr usize page_pool_page_bytes = 16 * 1024;

// A reservation whose prefix [base, base + committed) is committed. Owned by one owner,
// which releases it; a released Range is all zero.
// `base` is aligned to os::page_bytes(); `reserved` and `committed` are page
// multiples with committed <= reserved. The owner's thread alone calls the
// members. A Range copied by value is the same reservation, not a second
// one: only one copy may be released.
struct Range {
    u8* base;
    usize reserved;
    usize committed;

    // Grows the committed prefix to at least `bytes` (rounded up to os::page_bytes()).
    // `limit` if bytes > reserved or the system cannot back it; unchanged then.
    // A request at or below `committed` succeeds and changes nothing. Newly
    // committed bytes read as zero the first time.
    [[nodiscard]] Status commit_to(usize bytes);
    // Shrinks the committed prefix to `bytes` rounded up to a page; the rest reads zero
    // when committed again.
    // A request at or above `committed` succeeds and changes nothing. On a
    // failure of the system the Range is unchanged and the status is the
    // system's.
    [[nodiscard]] Status decommit_to(usize bytes);
    // Releases the reservation and zeroes the record; a zero Range is left as
    // it is. Traps with Fault::system if the system refuses.
    void release();
};
// Reserves `bytes` rounded up to a page multiple; nothing committed.
// `invalid` for zero bytes; `limit` when the rounded size is not representable
// or the system has no such range. Nothing is reserved on failure. The caller
// owns the Range and releases it.
[[nodiscard]] Result<Range> range_reserve(usize bytes);

// A position of an arena, from `Arena::mark`; meaningful only to that arena.
struct ArenaMark { usize offset; };

// A bump allocator over one Range, owned by one thread, which alone calls its
// members. Storage taken is valid until a `release_to` to a mark at or before
// it, or `destroy`. Nothing taken is ever given back individually.
struct Arena {
    Range range;
    usize used;   // bytes handed out, from range.base
    usize step;   // the next commit step, doubling from arena_first_step to arena_last_step

    // Storage for `bytes` at `alignment` (a power of two up to os::page_bytes()), its
    // contents unspecified. Traps with Fault::memory if the reservation bound would be
    // exceeded or the system cannot commit. A zero size returns the aligned current
    // position and advances nothing.
    // Past the committed prefix, commits maximum(shortfall, step) rounded to a
    // page and never beyond the reservation, then doubles `step` up to
    // arena_last_step. An alignment that is not a power of two or exceeds the
    // page traps with Fault::invariant.
    [[nodiscard]] u8* take(usize bytes, usize alignment);
    // As take, zero-filled.
    [[nodiscard]] u8* take_zeroed(usize bytes, usize alignment);
    // As take, but `limit` (and nothing taken) when the reservation bound would be exceeded;
    // still traps when the system cannot commit within the bound.
    // A size whose end is not representable is `limit` too. On `limit` the
    // value is null and the arena is unchanged.
    [[nodiscard]] Result<u8*> try_take(usize bytes, usize alignment);
    // `count` elements of T at alignof(T), the size product checked (`limit`/trap as above).
    // T is an implicit-lifetime, trivially copyable aggregate; the elements'
    // lifetimes begin when they are written.
    template <typename T> [[nodiscard]] T* take_array(usize count);
    template <typename T> [[nodiscard]] Result<T*> try_take_array(usize count);
    // One T (or `count` of them), zero-filled: the only way MIR places an object in an arena
    // (amendment core-8). T is an implicit-lifetime, trivially copyable aggregate with no default
    // member initializers, so zero bytes are a valid value of it. Traps as take.
    template <typename T> [[nodiscard]] T* make();
    template <typename T> [[nodiscard]] T* make_array(usize count);
    [[nodiscard]] ArenaMark mark() const;
    // Rewinds to `mark` (which must come from this arena and not lie beyond `used`), ending
    // the lifetime of everything taken since; decommits committed bytes beyond the mark's
    // offset rounded up to a page plus arena_hysteresis.
    // A mark beyond `used` traps with Fault::invariant. Bytes before the mark
    // are untouched. If the system refuses the decommit, the committed prefix
    // stays as it was.
    void release_to(ArenaMark mark);
    // Releases the range (trapping with Fault::system if the system refuses)
    // and zeroes the record, ending the lifetime of everything taken.
    void destroy();
};
// An arena that may grow to `reservation_bound` bytes (rounded up to a page multiple).
// The bound is rounded up to a multiple of 16 KiB, a page multiple on every
// supported system. Nothing is committed until the first take. `invalid` for
// a zero bound; `limit` when the rounded bound is not representable or the
// system has no such range; nothing is reserved on failure. The caller owns
// the arena and destroys it.
[[nodiscard]] Result<Arena> arena_create(usize reservation_bound);

template <typename T>
T* Arena::take_array(usize count) {
    Result<usize> bytes = mul(count, static_cast<usize>(sizeof(T)));
    if (bytes.status != Status::ok) {
        trap(Fault::memory, MIR_SITE);
    }
    u8* storage = take(bytes.value, alignof(T));
    return reinterpret_cast<T*>(storage);
}

template <typename T>
T* Arena::make() {
    u8* storage = take_zeroed(sizeof(T), alignof(T));
    T* object = reinterpret_cast<T*>(storage);
    return object;
}

template <typename T>
T* Arena::make_array(usize count) {
    Result<usize> bytes = mul(count, static_cast<usize>(sizeof(T)));
    if (bytes.status != Status::ok) {
        trap(Fault::memory, MIR_SITE);
    }
    u8* storage = take_zeroed(bytes.value, alignof(T));
    T* elements = reinterpret_cast<T*>(storage);
    return elements;
}

template <typename T>
Result<T*> Arena::try_take_array(usize count) {
    Result<usize> bytes = mul(count, static_cast<usize>(sizeof(T)));
    if (bytes.status != Status::ok) {
        return failure<T*>(Status::limit);
    }
    Result<u8*> storage = try_take(bytes.value, alignof(T));
    if (storage.status != Status::ok) {
        return failure<T*>(storage.status);
    }
    T* elements = reinterpret_cast<T*>(storage.value);
    return success(elements);
}

// Pages of page_pool_page_bytes, owned by one thread, which alone calls its
// members. A page taken is the taker's until it is given back or the pool is
// destroyed. The pool hands out at most `page_bound` pages at once; pages
// given back are handed out again before new ones are carved.
struct PagePool {
    Range range;
    usize carved;     // pages ever handed out from the range, in page units
    u8* free_head;    // a free page whose first 8 bytes hold the next free page, or null
    usize free_count;

    // A page of page_pool_page_bytes, 16 KiB-aligned, contents unspecified; `limit` when the
    // pool's bound is reached and no page is free; traps if the system cannot commit.
    // The most recently given page is taken first. New pages are committed in
    // runs of at least 16 pages. On `limit` the value is null and the pool is
    // unchanged.
    [[nodiscard]] Result<u8*> take_page();
    // Returns a page from this pool (trap if it is not one).
    // A page is this pool's when it is one of the pages carved so far, at its
    // start; anything else traps with Fault::invariant. Giving a page twice is
    // a defect the pool does not detect. The page's first 8 bytes then hold
    // the free list; its contents are not preserved.
    void give_page(u8* page);
    // Releases the range (trapping with Fault::system if the system refuses)
    // and zeroes the record; every page taken ends with it.
    void destroy();
};
// A pool that holds `page_bound` pages: it reserves page_bound pages plus one
// of slack, so the first page can be aligned to 16 KiB inside the reservation
// on 4 KiB and 16 KiB page systems alike. `invalid` for a zero bound; `limit`
// when the size is not representable or the system has no such range; nothing
// is reserved on failure. The caller owns the pool and destroys it.
[[nodiscard]] Result<PagePool> page_pool_create(usize page_bound);

// Blocks of `block_bytes`, owned by one thread, which alone calls its members.
// A block taken is the taker's until it is given back or the pool is
// destroyed. Blocks given back are handed out again, most recent first,
// before new ones are carved.
struct BlockPool {
    Range range;
    usize block_bytes;  // a multiple of 8, at least 8; blocks are aligned to the largest power of two dividing it, at most 16
    usize carved;
    u8* free_head;

    // A block, contents unspecified. `limit` (value null, pool unchanged) when
    // every block of the reservation is carved and none is free: the pool
    // holds floor(R / block_bytes) blocks, where R is block_bytes * block_bound
    // rounded up to 16 KiB, at least block_bound. Traps with Fault::memory if
    // the system cannot commit; new blocks are committed in runs of at least
    // arena_first_step bytes.
    [[nodiscard]] Result<u8*> take();
    // Returns a block from this pool: one carved so far, at its start
    // (anything else traps with Fault::invariant). Giving a block twice is a
    // defect the pool does not detect. The block's first 8 bytes then hold the
    // free list; its contents are not preserved.
    void give(u8* block);
    // Releases the range (trapping with Fault::system if the system refuses)
    // and zeroes the record; every block taken ends with it.
    void destroy();
};
// `invalid` when block_bytes is not a multiple of 8 of at least 8, or the
// bound is zero; `limit` when block_bytes * block_bound rounded up to 16 KiB
// is not representable or the system has no such range; nothing is reserved
// on failure. The caller owns the pool and destroys it.
[[nodiscard]] Result<BlockPool> block_pool_create(usize block_bytes, usize block_bound);

} // namespace mir::core
