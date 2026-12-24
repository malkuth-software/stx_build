// MIR.Core module 3, `memory`: Range, Arena, PagePool and BlockPool over the
// address-space calls of `os`. The header's comments are the contract; this
// file states how each definition meets it.
//
// Sanitized build. Every poisoned byte lies inside a Range's committed
// prefix: an arena keeps [used, committed) poisoned (and the alignment gaps
// before `used`), a pool keeps each free page or block poisoned except its
// first 8 bytes, and a Range unpoisons whatever it decommits or releases, so
// no stale poison survives on address space the process may map again.

#include "mir/core/memory.hpp"
#include "mir/core/os.hpp"

#if defined(MIR_SANITIZE)
// AddressSanitizer's manual poisoning entry points (sanitizer/asan_interface.h),
// declared here because no system header is included.
extern "C" void __asan_poison_memory_region(void const volatile* address, mir::core::usize size);
extern "C" void __asan_unpoison_memory_region(void const volatile* address, mir::core::usize size);
#endif

namespace mir::core {

namespace {

// The rounding of every reservation bound: the largest page of the supported
// systems (Apple AArch64), a multiple of the page on all of them.
constexpr usize reservation_granule = 16 * 1024;

// A page pool commits at least this many pages at a time.
constexpr usize page_pool_commit_pages = 16;

// The first 8 bytes of a free page or block hold the next free one's address.
constexpr usize free_link_bytes = 8;

// Marks [at, at + count) unaddressable in the sanitized build; no code
// otherwise.
__attribute__((always_inline)) inline void poison(u8* at, usize count) {
#if defined(MIR_SANITIZE)
    if (count != 0) {
        __asan_poison_memory_region(at, count);
    }
#else
    (void)at;
    (void)count;
#endif
}

__attribute__((always_inline)) inline void unpoison(u8* at, usize count) {
#if defined(MIR_SANITIZE)
    if (count != 0) {
        __asan_unpoison_memory_region(at, count);
    }
#else
    (void)at;
    (void)count;
#endif
}

[[nodiscard]] u8* address_of_link(u64 link) {
    uptr address = static_cast<uptr>(link);
    return reinterpret_cast<u8*>(address);
}

[[nodiscard]] u64 link_of_address(const u8* address) {
    uptr value = reinterpret_cast<uptr>(address);
    return static_cast<u64>(value);
}

// The reservation of a bound rounded to the granule; `invalid` for zero.
[[nodiscard]] Result<Range> reserve_bound(usize bytes) {
    if (bytes == 0) {
        return failure<Range>(Status::invalid);
    }
    Result<usize> rounded = align_up(bytes, reservation_granule);
    if (rounded.status != Status::ok) {
        return failure<Range>(Status::limit);
    }
    Result<Range> range = range_reserve(rounded.value);
    return range;
}

} // namespace

// ---- Range -------------------------------------------------------------------

Status Range::commit_to(usize bytes) {
    if (bytes <= committed) {
        return Status::ok;
    }
    if (bytes > reserved) {
        return Status::limit;
    }
    // bytes <= reserved and reserved is a page multiple, so the rounding is
    // representable and stays within the reservation.
    Result<usize> target = align_up(bytes, os::page_bytes());
    require(target.status == Status::ok && target.value <= reserved, MIR_SITE);
    Status status = os::commit(base + committed, target.value - committed);
    if (status != Status::ok) {
        return Status::limit;
    }
    committed = target.value;
    return Status::ok;
}

Status Range::decommit_to(usize bytes) {
    if (bytes >= committed) {
        return Status::ok;
    }
    // bytes < committed <= reserved: the rounding is representable.
    Result<usize> target = align_up(bytes, os::page_bytes());
    require(target.status == Status::ok, MIR_SITE);
    if (target.value >= committed) {
        return Status::ok;
    }
    u8* start = base + target.value;
    usize count = committed - target.value;
    Status status = os::decommit(start, count);
    if (status != Status::ok) {
        return status;
    }
    unpoison(start, count);
    committed = target.value;
    return Status::ok;
}

void Range::release() {
    if (base == nullptr) {
        return;
    }
    unpoison(base, committed);
    Status status = os::release(base, reserved);
    if (status != Status::ok) {
        trap(Fault::system, MIR_SITE);
    }
    base = nullptr;
    reserved = 0;
    committed = 0;
}

Result<Range> range_reserve(usize bytes) {
    if (bytes == 0) {
        return failure<Range>(Status::invalid);
    }
    Result<usize> rounded = align_up(bytes, os::page_bytes());
    if (rounded.status != Status::ok) {
        return failure<Range>(Status::limit);
    }
    Result<u8*> reservation = os::reserve(rounded.value);
    if (reservation.status != Status::ok) {
        return failure<Range>(reservation.status);
    }
    Range range = {reservation.value, rounded.value, 0};
    return success(range);
}

// ---- Arena -------------------------------------------------------------------

namespace {

// The growth path: commits enough for the committed prefix to reach `needed`
// (committed < needed <= reserved), at least one step, never beyond the
// reservation; poisons the new bytes; doubles the step. Traps with
// Fault::memory when the system cannot commit.
__attribute__((noinline)) void arena_grow(Arena& arena, usize needed) {
    Range& range = arena.range;
    usize before = range.committed;
    usize shortfall = needed - before;
    usize request = maximum(shortfall, arena.step);
    usize target = range.reserved;
    Result<usize> end = add(before, request);
    if (end.status == Status::ok) {
        target = minimum(end.value, range.reserved);
    }
    Status status = range.commit_to(target);
    if (status != Status::ok) {
        trap(Fault::memory, MIR_SITE);
    }
    poison(range.base + before, range.committed - before);
    arena.step = minimum(arena.step * 2, arena_last_step);
}

// The one path of `take` and `try_take`: the aligned start and the end are
// computed once and the end compared with the committed prefix; only past it
// does the growth path run. The range's base is page-aligned and the
// alignment is at most a page, so aligning the offset aligns the address.
__attribute__((always_inline)) inline Result<u8*> arena_take(Arena& arena, usize bytes, usize alignment) {
    require(alignment <= os::page_bytes(), MIR_SITE);
    Result<usize> start = align_up(arena.used, alignment);
    if (start.status != Status::ok) {
        return failure<u8*>(Status::limit);
    }
    u8* storage = arena.range.base + start.value;
    if (bytes == 0) {
        return success(storage);
    }
    Result<usize> end = add(start.value, bytes);
    if (end.status != Status::ok || end.value > arena.range.reserved) {
        return failure<u8*>(Status::limit);
    }
    if (__builtin_expect(end.value > arena.range.committed, 0)) {
        arena_grow(arena, end.value);
    }
    arena.used = end.value;
    unpoison(storage, bytes);
    return success(storage);
}

} // namespace

u8* Arena::take(usize bytes, usize alignment) {
    Result<u8*> taken = arena_take(*this, bytes, alignment);
    if (taken.status != Status::ok) {
        trap(Fault::memory, MIR_SITE);
    }
    return taken.value;
}

u8* Arena::take_zeroed(usize bytes, usize alignment) {
    u8* storage = take(bytes, alignment);
    MutableBytes zeroed = {storage, bytes};
    fill(zeroed, 0);
    return storage;
}

Result<u8*> Arena::try_take(usize bytes, usize alignment) {
    Result<u8*> taken = arena_take(*this, bytes, alignment);
    return taken;
}

ArenaMark Arena::mark() const {
    ArenaMark position = {used};
    return position;
}

void Arena::release_to(ArenaMark mark) {
    require(mark.offset <= used, MIR_SITE);
    poison(range.base + mark.offset, used - mark.offset);
    used = mark.offset;
    // mark.offset <= reserved, a page multiple: the rounding is representable.
    Result<usize> rounded = align_up(mark.offset, os::page_bytes());
    require(rounded.status == Status::ok, MIR_SITE);
    Result<usize> keep = add(rounded.value, arena_hysteresis);
    if (keep.status != Status::ok || keep.value >= range.committed) {
        return;
    }
    Status decommitted = range.decommit_to(keep.value);
    if (decommitted != Status::ok) {
        // The committed prefix stays as it was; rewinding is complete without
        // the decommit.
        return;
    }
}

void Arena::destroy() {
    range.release();
    used = 0;
    step = 0;
}

Result<Arena> arena_create(usize reservation_bound) {
    Result<Range> range = reserve_bound(reservation_bound);
    if (range.status != Status::ok) {
        return failure<Arena>(range.status);
    }
    Arena arena = {range.value, 0, arena_first_step};
    return success(arena);
}

// ---- PagePool ----------------------------------------------------------------

namespace {

// The offset of the first 16 KiB-aligned page from the range's base: 0 on a
// 16 KiB page system, below 16 KiB elsewhere. It places pages and never
// reaches a value: the pool's capacity does not depend on it.
[[nodiscard]] usize page_pool_first_offset(const PagePool& pool) {
    uptr base = reinterpret_cast<uptr>(pool.range.base);
    uptr mask = static_cast<uptr>(page_pool_page_bytes - 1);
    uptr first = (base + mask) & ~mask;
    return static_cast<usize>(first - base);
}

} // namespace

Result<u8*> PagePool::take_page() {
    if (free_head != nullptr) {
        u8* page = free_head;
        free_head = address_of_link(load_le64(page));
        free_count -= 1;
        unpoison(page, page_pool_page_bytes);
        return success(page);
    }
    // The reservation holds page_bound + 1 page slots, one of them the
    // alignment slack, so page_bound pages can be carved: the same count on
    // every host. A destroyed pool has no slots.
    usize slots = range.reserved / page_pool_page_bytes;
    if (carved + 1 >= slots) {
        return failure<u8*>(Status::limit);
    }
    usize start = page_pool_first_offset(*this) + carved * page_pool_page_bytes;
    usize end = start + page_pool_page_bytes;
    if (end > range.committed) {
        usize run = range.committed + page_pool_commit_pages * page_pool_page_bytes;
        usize target = minimum(maximum(end, run), range.reserved);
        Status status = range.commit_to(target);
        if (status != Status::ok) {
            trap(Fault::memory, MIR_SITE);
        }
    }
    carved += 1;
    u8* page = range.base + start;
    return success(page);
}

void PagePool::give_page(u8* page) {
    uptr address = reinterpret_cast<uptr>(page);
    uptr first = reinterpret_cast<uptr>(range.base) + page_pool_first_offset(*this);
    require(range.base != nullptr && address >= first, MIR_SITE);
    usize offset = static_cast<usize>(address - first);
    require(offset < carved * page_pool_page_bytes, MIR_SITE);
    require((offset & (page_pool_page_bytes - 1)) == 0, MIR_SITE);
    store_le64(page, link_of_address(free_head));
    free_head = page;
    free_count += 1;
    poison(page + free_link_bytes, page_pool_page_bytes - free_link_bytes);
}

void PagePool::destroy() {
    range.release();
    carved = 0;
    free_head = nullptr;
    free_count = 0;
}

Result<PagePool> page_pool_create(usize page_bound) {
    if (page_bound == 0) {
        return failure<PagePool>(Status::invalid);
    }
    Result<usize> pages = add(page_bound, static_cast<usize>(1));
    if (pages.status != Status::ok) {
        return failure<PagePool>(Status::limit);
    }
    Result<usize> bytes = mul(pages.value, page_pool_page_bytes);
    if (bytes.status != Status::ok) {
        return failure<PagePool>(Status::limit);
    }
    Result<Range> range = reserve_bound(bytes.value);
    if (range.status != Status::ok) {
        return failure<PagePool>(range.status);
    }
    PagePool pool = {range.value, 0, nullptr, 0};
    return success(pool);
}

// ---- BlockPool ---------------------------------------------------------------

Result<u8*> BlockPool::take() {
    if (free_head != nullptr) {
        u8* block = free_head;
        free_head = address_of_link(load_le64(block));
        unpoison(block, block_bytes);
        return success(block);
    }
    require(block_bytes != 0, MIR_SITE);
    usize capacity = range.reserved / block_bytes;
    if (carved == capacity) {
        return failure<u8*>(Status::limit);
    }
    usize start = carved * block_bytes;
    usize end = start + block_bytes;
    if (end > range.committed) {
        usize run = range.committed + arena_first_step;
        usize target = minimum(maximum(end, run), range.reserved);
        Status status = range.commit_to(target);
        if (status != Status::ok) {
            trap(Fault::memory, MIR_SITE);
        }
    }
    carved += 1;
    u8* block = range.base + start;
    return success(block);
}

void BlockPool::give(u8* block) {
    uptr address = reinterpret_cast<uptr>(block);
    uptr base_address = reinterpret_cast<uptr>(range.base);
    require(range.base != nullptr && address >= base_address, MIR_SITE);
    usize offset = static_cast<usize>(address - base_address);
    require(offset < carved * block_bytes, MIR_SITE);
    require(offset % block_bytes == 0, MIR_SITE);
    store_le64(block, link_of_address(free_head));
    free_head = block;
    poison(block + free_link_bytes, block_bytes - free_link_bytes);
}

void BlockPool::destroy() {
    range.release();
    block_bytes = 0;
    carved = 0;
    free_head = nullptr;
}

Result<BlockPool> block_pool_create(usize block_bytes, usize block_bound) {
    if (block_bytes < free_link_bytes || (block_bytes & 7) != 0 || block_bound == 0) {
        return failure<BlockPool>(Status::invalid);
    }
    Result<usize> bytes = mul(block_bytes, block_bound);
    if (bytes.status != Status::ok) {
        return failure<BlockPool>(Status::limit);
    }
    Result<Range> range = reserve_bound(bytes.value);
    if (range.status != Status::ok) {
        return failure<BlockPool>(range.status);
    }
    BlockPool pool = {range.value, block_bytes, 0, nullptr};
    return success(pool);
}

} // namespace mir::core
