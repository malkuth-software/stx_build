// MIR.Core module 1, `base`: the out-of-line definitions of base.hpp. The
// header's comments are the contract; this file states only how each
// definition meets it.

#include "mir/core/base.hpp"

namespace mir::core {

// Both hosts are little-endian; only the little-endian implementation of the
// loads, stores and the table hash is written.
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "MIR hosts are little-endian");

// ---- Trap ------------------------------------------------------------------

namespace {

// The states of the trap record's claim word. The first trap moves it from
// `trap_unclaimed` to `trap_claimed` by compare-exchange, writes the fault and
// site, then stores `trap_published` with release order, so a reader that
// observes `trap_published` with acquire order also observes the fault and
// site; a reader never reads them while they are being written.
constexpr u32 trap_unclaimed = 0;
constexpr u32 trap_claimed = 1;
constexpr u32 trap_published = 2;

// The one trap record of the process, owned by `trap` (its only writer).
// `fault` and `site` are written once, by the claiming trap, before the claim
// word is published. `count` counts every trap, the first included.
struct TrapState {
    Atomic<u32> claim;
    Fault fault;
    Site site;
    Atomic<u32> count;
};

constinit TrapState trap_state = {{trap_unclaimed}, Fault{}, {nullptr, 0}, {0}};

// The installed hook's address, 0 when none; written by `set_trap_hook` with
// release order and read by the first trap with acquire order.
constinit Atomic<uptr> trap_hook = {0};

} // namespace

void set_trap_hook(TrapHook hook) {
    uptr address = reinterpret_cast<uptr>(hook);
    trap_hook.store(address, MemoryOrder::release);
}

TrapRecord last_trap() {
    TrapRecord record = {Fault{}, {nullptr, 0}, 0};
    u32 claim = trap_state.claim.load(MemoryOrder::acquire);
    if (claim != trap_published) {
        return record;
    }
    record.fault = trap_state.fault;
    record.site = trap_state.site;
    record.count = trap_state.count.load(MemoryOrder::relaxed);
    return record;
}

__attribute__((noinline)) void trap(Fault fault, Site site) {
    u32 expected = trap_unclaimed;
    bool first = trap_state.claim.compare_exchange(expected, trap_claimed, MemoryOrder::acquire_release, MemoryOrder::acquire);
    if (!first) {
        trap_state.count.fetch_add(1, MemoryOrder::relaxed);
        __builtin_trap();
    }
    trap_state.fault = fault;
    trap_state.site = site;
    trap_state.count.fetch_add(1, MemoryOrder::relaxed);
    trap_state.claim.store(trap_published, MemoryOrder::release);
    uptr address = trap_hook.load(MemoryOrder::acquire);
    if (address != 0) {
        TrapHook hook = reinterpret_cast<TrapHook>(address);
        TrapRecord record = {fault, site, trap_state.count.load(MemoryOrder::relaxed)};
        hook(record);
    }
    __builtin_trap();
}

// ---- Alignment -------------------------------------------------------------

Result<usize> align_up(usize value, usize alignment) {
    require(is_power_of_two(alignment), MIR_SITE);
    usize mask = alignment - 1;
    Result<usize> bumped = add(value, mask);
    if (bumped.status != Status::ok) {
        return failure<usize>(Status::limit);
    }
    usize aligned = bumped.value & ~mask;
    return success(aligned);
}

usize align_down(usize value, usize alignment) {
    require(is_power_of_two(alignment), MIR_SITE);
    usize mask = alignment - 1;
    usize aligned = value & ~mask;
    return aligned;
}

// ---- Loads and stores ------------------------------------------------------

// Each load copies the width's bytes into a local of the unsigned type, which
// on a little-endian host is the little-endian value; the big-endian forms
// swap it. Each store is the mirror image.

u16 load_le16(const u8* at) {
    u16 value = 0;
    __builtin_memcpy(&value, at, sizeof(value));
    return value;
}

u32 load_le32(const u8* at) {
    u32 value = 0;
    __builtin_memcpy(&value, at, sizeof(value));
    return value;
}

u64 load_le64(const u8* at) {
    u64 value = 0;
    __builtin_memcpy(&value, at, sizeof(value));
    return value;
}

u16 load_be16(const u8* at) {
    u16 value = load_le16(at);
    return byte_swap(value);
}

u32 load_be32(const u8* at) {
    u32 value = load_le32(at);
    return byte_swap(value);
}

u64 load_be64(const u8* at) {
    u64 value = load_le64(at);
    return byte_swap(value);
}

void store_le16(u8* at, u16 value) {
    __builtin_memcpy(at, &value, sizeof(value));
}

void store_le32(u8* at, u32 value) {
    __builtin_memcpy(at, &value, sizeof(value));
}

void store_le64(u8* at, u64 value) {
    __builtin_memcpy(at, &value, sizeof(value));
}

void store_be16(u8* at, u16 value) {
    u16 swapped = byte_swap(value);
    __builtin_memcpy(at, &swapped, sizeof(swapped));
}

void store_be32(u8* at, u32 value) {
    u32 swapped = byte_swap(value);
    __builtin_memcpy(at, &swapped, sizeof(swapped));
}

void store_be64(u8* at, u64 value) {
    u64 swapped = byte_swap(value);
    __builtin_memcpy(at, &swapped, sizeof(swapped));
}

// ---- Byte ranges -----------------------------------------------------------

// A zero count makes no call in every operation below: the builtins' pointer
// arguments are declared non-null, and an empty span may carry a null `data`.

void copy(MutableBytes destination, Bytes source) {
    require(destination.count >= source.count, MIR_SITE);
    if (source.count == 0) {
        return;
    }
    // Only the first `source.count` bytes of the destination are written, so
    // disjointness is required of those bytes alone. Valid ranges do not wrap
    // the address space, so the sums do not overflow.
    uptr destination_start = reinterpret_cast<uptr>(destination.data);
    uptr source_start = reinterpret_cast<uptr>(source.data);
    bool destination_first = destination_start + source.count <= source_start;
    bool source_first = source_start + source.count <= destination_start;
    require(destination_first || source_first, MIR_SITE);
    __builtin_memcpy(destination.data, source.data, source.count);
}

void move_bytes(MutableBytes destination, Bytes source) {
    require(destination.count >= source.count, MIR_SITE);
    if (source.count == 0) {
        return;
    }
    __builtin_memmove(destination.data, source.data, source.count);
}

void fill(MutableBytes destination, u8 value) {
    if (destination.count == 0) {
        return;
    }
    __builtin_memset(destination.data, value, destination.count);
}

bool equal(Bytes a, Bytes b) {
    if (a.count != b.count) {
        return false;
    }
    if (a.count == 0) {
        return true;
    }
    int order = __builtin_memcmp(a.data, b.data, a.count);
    return order == 0;
}

i32 compare(Bytes a, Bytes b) {
    usize common = minimum(a.count, b.count);
    if (common != 0) {
        // memcmp orders by unsigned byte; only its sign is defined.
        int order = __builtin_memcmp(a.data, b.data, common);
        if (order < 0) {
            return -1;
        }
        if (order > 0) {
            return 1;
        }
    }
    if (a.count < b.count) {
        return -1;
    }
    if (a.count > b.count) {
        return 1;
    }
    return 0;
}

// ---- Table hash ------------------------------------------------------------

// wyhash, final version 4.2, by Wang Yi, released into the public domain under
// The Unlicense: wyhash.h at commit f58bb2adcca0275a648348a27745eebeec0e6d97
// of github.com/wangyi-fudan/wyhash, transcribed for seed 0, the default
// secret `_wyp`, WYHASH_32BIT_MUM 0 and WYHASH_CONDOM 1 (the defaults). With
// WYHASH_CONDOM 1 the reference's `_wymum` replaces its operands with the low
// and high halves of their 128-bit product; it xors the halves into them only
// for WYHASH_CONDOM 2. Every read goes through load_le64 (`_wyr8`), load_le32
// (`_wyr4`) and `read_three` (`_wyr3`), each within `bytes`.

namespace {

constexpr u64 wyp0 = 0x2d358dccaa6c78a5;
constexpr u64 wyp1 = 0x8bb84b93962eacc9;
constexpr u64 wyp2 = 0x4b33a62ed433d4a3;
constexpr u64 wyp3 = 0x4d5a2da51de1aa47;

// The halves of a 64-by-64-bit product (`_wymum` with WYHASH_CONDOM 1).
struct Product {
    u64 low;
    u64 high;
};

[[nodiscard]] constexpr Product multiply_full(u64 a, u64 b) {
    u128 wide = static_cast<u128>(a) * static_cast<u128>(b);
    Product product = {static_cast<u64>(wide), static_cast<u64>(wide >> 64)};
    return product;
}

// `_wymix`: the xor of the product's halves.
[[nodiscard]] constexpr u64 mix(u64 a, u64 b) {
    Product product = multiply_full(a, b);
    return product.low ^ product.high;
}

// The reference's `seed ^= _wymix(seed ^ secret[0], secret[1])` for seed 0,
// evaluated once at compile time.
constexpr u64 seed_zero = mix(0 ^ wyp0, wyp1);

// `_wyr3`: the first, middle and last byte of a 1-to-3-byte input.
[[nodiscard]] u64 read_three(const u8* at, usize count) {
    u64 first = static_cast<u64>(at[0]);
    u64 middle = static_cast<u64>(at[count >> 1]);
    u64 last = static_cast<u64>(at[count - 1]);
    return (first << 16) | (middle << 8) | last;
}

// The reference's final two steps, shared by both entry points.
[[nodiscard]] u64 finish(u64 a, u64 b, u64 seed, usize count) {
    u64 left = a ^ wyp1;
    u64 right = b ^ seed;
    Product product = multiply_full(left, right);
    u64 length = static_cast<u64>(count);
    return mix(product.low ^ wyp0 ^ length, product.high ^ wyp1);
}

} // namespace

u64 table_hash(Bytes bytes) {
    const u8* at = bytes.data;
    usize count = bytes.count;
    u64 seed = seed_zero;
    u64 a = 0;
    u64 b = 0;
    if (count <= 16) {
        if (count >= 4) {
            // Two overlapping 4-byte reads from each end; `quarter` is 4 for
            // 8..16 bytes and 0 for 4..7 bytes.
            usize quarter = (count >> 3) << 2;
            u64 head = static_cast<u64>(load_le32(at));
            u64 head_inner = static_cast<u64>(load_le32(at + quarter));
            u64 tail = static_cast<u64>(load_le32(at + count - 4));
            u64 tail_inner = static_cast<u64>(load_le32(at + count - 4 - quarter));
            a = (head << 32) | head_inner;
            b = (tail << 32) | tail_inner;
        } else if (count > 0) {
            a = read_three(at, count);
        }
        return finish(a, b, seed, count);
    }
    usize remaining = count;
    if (remaining >= 48) {
        u64 seed_one = seed;
        u64 seed_two = seed;
        do {
            seed = mix(load_le64(at) ^ wyp1, load_le64(at + 8) ^ seed);
            seed_one = mix(load_le64(at + 16) ^ wyp2, load_le64(at + 24) ^ seed_one);
            seed_two = mix(load_le64(at + 32) ^ wyp3, load_le64(at + 40) ^ seed_two);
            at += 48;
            remaining -= 48;
        } while (remaining >= 48);
        seed ^= seed_one ^ seed_two;
    }
    while (remaining > 16) {
        seed = mix(load_le64(at) ^ wyp1, load_le64(at + 8) ^ seed);
        remaining -= 16;
        at += 16;
    }
    // 1..16 bytes remain; the last 16 bytes of the input end at `at + remaining`
    // and lie inside it because the input is longer than 16 bytes.
    a = load_le64(at + remaining - 16);
    b = load_le64(at + remaining - 8);
    return finish(a, b, seed, count);
}

// table_hash over the eight little-endian bytes of `value`: for a count of 8,
// `quarter` is 4, so a = (bytes 0..3 << 32) | bytes 4..7, which is `value`
// rotated by 32, and b = (bytes 4..7 << 32) | bytes 0..3, which is `value`.
u64 table_hash_u64(u64 value) {
    u64 a = (value << 32) | (value >> 32);
    u64 b = value;
    return finish(a, b, seed_zero, 8);
}

} // namespace mir::core

// ---- Symbols the compiler itself references -------------------------------
//
// MIR declares no virtual function, but a compiler places these in a vtable
// for a pure or deleted virtual, and no C++ runtime is linked (amendment
// core-1): define them as traps so that an image never needs libc++abi or a
// C runtime for them. `_purecall` is the Microsoft name, the others the
// Itanium names; each is defined on every system, which costs nothing where
// it is not referenced.
extern "C" [[noreturn]] void __cxa_pure_virtual() {
    ::mir::core::trap(::mir::core::Fault::unreachable, MIR_SITE);
}

extern "C" [[noreturn]] void __cxa_deleted_virtual() {
    ::mir::core::trap(::mir::core::Fault::unreachable, MIR_SITE);
}

extern "C" [[noreturn]] int _purecall() {
    ::mir::core::trap(::mir::core::Fault::unreachable, MIR_SITE);
}
