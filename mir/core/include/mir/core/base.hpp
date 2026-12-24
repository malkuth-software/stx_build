#pragma once

// MIR.Core module 1, `base`: the fixed-width types, the one failure
// vocabulary of MIR (Status, Result, Fault, trap), borrowed spans, typed
// handles, checked integer and alignment arithmetic, bit counts, byte order,
// byte-range operations, atomics with spelled orders and the in-memory table
// hash. It includes nothing: every type comes from the compiler's predefined
// macros and every operation from the admitted builtins (brief, section 2).
//
// Placement (integrator, 2026-12-23, confirmed by the brief's amendment
// core-2): `Atomic`, the fences and `table_hash` live here rather than in
// `thread` and `hash`, because lower modules need them and a module includes
// only lower-numbered modules. `Program` numbers the programs of MIR, for the
// per-program ranges of identity kinds (`hash`) and finding identities
// (`finding`).
//
// Dialect, as amended: no type in MIR has a user-provided constructor,
// destructor or assignment; no `#if` on a predefined operating-system or
// architecture macro (variants are chosen by the manifest's `when` lines);
// constexpr functions are admitted, consteval is not; MIR declares no
// virtual function (an interface with several implementations is a
// constant-initialized record of function pointers taking a leading
// `void* self`); MIR defines no variadic function.

namespace mir::core {

// ---- Fixed-width types ---------------------------------------------------

using u8 = __UINT8_TYPE__;
using u16 = __UINT16_TYPE__;
using u32 = __UINT32_TYPE__;
using u64 = __UINT64_TYPE__;
using i8 = __INT8_TYPE__;
using i16 = __INT16_TYPE__;
using i32 = __INT32_TYPE__;
using i64 = __INT64_TYPE__;
using usize = __SIZE_TYPE__;
using isize = __PTRDIFF_TYPE__;
using uptr = __UINTPTR_TYPE__;
using u128 = unsigned __int128;

static_assert(sizeof(u8) == 1 && sizeof(u16) == 2 && sizeof(u32) == 4 && sizeof(u64) == 8, "fixed widths");
static_assert(sizeof(usize) == 8 && sizeof(uptr) == 8, "MIR runs on 64-bit hosts only");

// Never apply `/` or `%` to u128: the compiler calls a runtime helper
// (__udivti3, __umodti3) that MIR does not link on every system. `number`
// provides the division.

// ---- Programs ------------------------------------------------------------

// The programs of MIR, numbered as in the plan's table (planning/MIR.md,
// section 4). The numbers are part of stored formats (identity-kind and
// finding-identity ranges) and never change.
enum class Program : u8 {
    core = 1,
    boot = 2,
    order = 3,
    base = 4,
    cache = 5,
    object = 6,
    insn = 7,
    link = 8,
    front = 9,
    tree = 10,
    parse = 11,
    abi = 12,
    sema = 13,
    express = 14,
    eval = 15,
    template_ = 16,
    ir = 17,
    lower = 18,
    opt = 19,
    mach = 20,
    priroda = 21,
    emit = 22,
    runtime = 23,
    driver = 24,
    build = 25,
    facts = 26,
    lint = 27,
    forensics = 28,
    port = 29,
    docs = 30,
};

// ---- Failure -------------------------------------------------------------

// The one enumeration of expected failures for all of MIR. Each declaration
// that returns it states what a failure leaves behind.
enum class Status : u8 {
    ok = 0,
    missing,     // the named thing does not exist
    exists,      // the thing to be created already exists
    denied,      // the system refused permission
    busy,        // held by another owner; retrying later may succeed
    limit,       // a stated bound (capacity, reservation, depth, length) would be exceeded
    corrupt,     // stored bytes contradict their own format
    invalid,     // the input breaks the operation's contract
    unsupported, // the operation or form is not provided on this system or for this input
    io,          // the device or system failed the transfer
    interrupted, // stopped by a request to stop
    exhausted,   // a counter or identity space has no further value to issue
};

// A value and the status of the operation that produced it. `value` is
// meaningful only when `status == Status::ok`, except where a declaration
// states what it holds on a named failure (for example, the size required on
// `limit`). Build through `success` and `failure`.
template <typename T>
struct Result {
    Status status;
    T value;
};

template <typename T>
[[nodiscard]] constexpr Result<T> success(T value) {
    Result<T> result = {Status::ok, value};
    return result;
}

template <typename T>
[[nodiscard]] constexpr Result<T> failure(Status status) {
    Result<T> result = {status, T{}};
    return result;
}

template <typename T>
[[nodiscard]] constexpr Result<T> failure(Status status, T value) {
    Result<T> result = {status, value};
    return result;
}

// The kinds of violated invariant that stop the process.
enum class Fault : u8 {
    invariant = 1, // an internal precondition or invariant does not hold
    memory,        // the machine could not commit memory MIR had reserved
    unreachable,   // control reached a point the design excludes
    system,        // an operating-system call that cannot fail by contract failed
};

// Where a trap was raised. `file` is a string literal with static storage.
struct Site {
    const char* file;
    u32 line;
};

#define MIR_SITE (::mir::core::Site{__FILE__, static_cast<::mir::core::u32>(__LINE__)})

// The first trap of the process, recorded before the hook runs. `count`
// counts every trap raised, including ones racing the first.
struct TrapRecord {
    Fault fault;
    Site site;
    u32 count;
};

// Called once, by the first trap only, after the record is written and
// before the process stops. It must not trap and must not return to MIR
// code paths that could trap again; it may write a report and return.
using TrapHook = void (*)(const TrapRecord& record);

// Installs `hook`, replacing any earlier one; null removes it. Not
// synchronized with a concurrent trap: install at start-up.
void set_trap_hook(TrapHook hook);

// The record of the first trap; `count == 0` when none has been raised.
[[nodiscard]] TrapRecord last_trap();

// Records `fault` and `site` (the first trap wins; later ones only count),
// runs the hook once, and executes __builtin_trap(). Never returns.
[[noreturn]] void trap(Fault fault, Site site);

// Traps with Fault::invariant at `site` unless `condition` holds. For
// internal preconditions only; external input is validated into a Status.
inline void require(bool condition, Site site) {
    if (__builtin_expect(!condition, 0)) {
        trap(Fault::invariant, site);
    }
}

// ---- Minimum and maximum -------------------------------------------------

template <typename T>
[[nodiscard]] constexpr T minimum(T a, T b) {
    if (b < a) {
        return b;
    }
    return a;
}

template <typename T>
[[nodiscard]] constexpr T maximum(T a, T b) {
    if (a < b) {
        return b;
    }
    return a;
}

// ---- Spans ---------------------------------------------------------------

// A borrowed, contiguous run of `count` elements at `data`. It owns nothing;
// its lifetime is the lifetime of the storage it borrows, which the producer
// of each span states. The subscript is unchecked and is for kernel
// interiors whose extent was established outside the loop; `first`, `last`
// and `slice` check and return `limit` when the request exceeds `count`.
template <typename T>
struct Span {
    T* data;
    usize count;

    [[nodiscard]] T& operator[](usize index) const { return data[index]; }

    // The first `n` elements; `limit` (and an empty span) if n > count.
    [[nodiscard]] Result<Span<T>> first(usize n) const {
        if (n > count) {
            return failure<Span<T>>(Status::limit);
        }
        Span<T> part = {data, n};
        return success(part);
    }

    // The last `n` elements; `limit` (and an empty span) if n > count.
    [[nodiscard]] Result<Span<T>> last(usize n) const {
        if (n > count) {
            return failure<Span<T>>(Status::limit);
        }
        Span<T> part = {data + (count - n), n};
        return success(part);
    }

    // `n` elements from `offset`; `limit` (and an empty span) unless
    // offset <= count and n <= count - offset.
    [[nodiscard]] Result<Span<T>> slice(usize offset, usize n) const {
        if (offset > count || n > count - offset) {
            return failure<Span<T>>(Status::limit);
        }
        Span<T> part = {data + offset, n};
        return success(part);
    }

    // Read-only view of the same elements. Adding `const` changes no meaning,
    // so the conversion is implicit.
    operator Span<const T>() const {
        Span<const T> view = {data, count};
        return view;
    }
};

using Bytes = Span<const u8>;
using MutableBytes = Span<u8>;

// The bytes of a string literal, without its terminator. The literal has
// static storage, so the span never dangles.
template <usize N>
[[nodiscard]] inline Bytes literal(const char (&text)[N]) {
    Bytes bytes = {reinterpret_cast<const u8*>(text), N - 1};
    return bytes;
}

// ---- Typed handles -------------------------------------------------------

// A handle into the table named by `Tag`: a 32-bit ordinal that a handle of
// another table cannot be confused with. The table that mints handles is
// append-only for the life of its storage, so a handle it issued stays valid
// while the table lives.
template <typename Tag>
struct Id {
    u32 ordinal;

    [[nodiscard]] constexpr bool operator==(Id other) const { return ordinal == other.ordinal; }
    [[nodiscard]] constexpr bool operator!=(Id other) const { return ordinal != other.ordinal; }
    [[nodiscard]] constexpr bool operator<(Id other) const { return ordinal < other.ordinal; }
};

// ---- Checked arithmetic --------------------------------------------------

// For T = u64 or usize. Return `limit` (and a zero value) on overflow; both
// operands must have the same type, so a narrowing mix does not deduce.
template <typename T>
[[nodiscard]] constexpr Result<T> add(T a, T b) {
    T sum = 0;
    if (__builtin_add_overflow(a, b, &sum)) {
        return failure<T>(Status::limit);
    }
    return success(sum);
}

template <typename T>
[[nodiscard]] constexpr Result<T> sub(T a, T b) {
    T difference = 0;
    if (__builtin_sub_overflow(a, b, &difference)) {
        return failure<T>(Status::limit);
    }
    return success(difference);
}

template <typename T>
[[nodiscard]] constexpr Result<T> mul(T a, T b) {
    T product = 0;
    if (__builtin_mul_overflow(a, b, &product)) {
        return failure<T>(Status::limit);
    }
    return success(product);
}

[[nodiscard]] constexpr bool is_power_of_two(u64 value) {
    return value != 0 && (value & (value - 1)) == 0;
}

// `alignment` must be a power of two (trap otherwise). `align_up` returns
// `limit` when the rounded value is not representable.
[[nodiscard]] Result<usize> align_up(usize value, usize alignment);
[[nodiscard]] usize align_down(usize value, usize alignment);

// ---- Bit counts and byte order -------------------------------------------

// Defined for zero: 64 leading zeros, 64 trailing zeros.
[[nodiscard]] constexpr u32 leading_zeros(u64 value) {
    if (value == 0) {
        return 64;
    }
    return static_cast<u32>(__builtin_clzll(value));
}

[[nodiscard]] constexpr u32 trailing_zeros(u64 value) {
    if (value == 0) {
        return 64;
    }
    return static_cast<u32>(__builtin_ctzll(value));
}

[[nodiscard]] constexpr u32 population(u64 value) {
    return static_cast<u32>(__builtin_popcountll(value));
}

[[nodiscard]] constexpr u16 byte_swap(u16 value) { return __builtin_bswap16(value); }
[[nodiscard]] constexpr u32 byte_swap(u32 value) { return __builtin_bswap32(value); }
[[nodiscard]] constexpr u64 byte_swap(u64 value) { return __builtin_bswap64(value); }

// Loads and stores at any alignment. `at` must address 2, 4 or 8 readable
// (writable) bytes; these are kernel boundaries and do not check.
[[nodiscard]] u16 load_le16(const u8* at);
[[nodiscard]] u32 load_le32(const u8* at);
[[nodiscard]] u64 load_le64(const u8* at);
[[nodiscard]] u16 load_be16(const u8* at);
[[nodiscard]] u32 load_be32(const u8* at);
[[nodiscard]] u64 load_be64(const u8* at);
void store_le16(u8* at, u16 value);
void store_le32(u8* at, u32 value);
void store_le64(u8* at, u64 value);
void store_be16(u8* at, u16 value);
void store_be32(u8* at, u32 value);
void store_be64(u8* at, u64 value);

// ---- Byte ranges ---------------------------------------------------------

// Copies all of `source` to the start of `destination`, which must not
// overlap it and must have room (trap otherwise).
void copy(MutableBytes destination, Bytes source);

// As `copy`, but the ranges may overlap.
void move_bytes(MutableBytes destination, Bytes source);

void fill(MutableBytes destination, u8 value);

// True when both ranges have the same count and the same bytes.
[[nodiscard]] bool equal(Bytes a, Bytes b);

// Lexicographic by unsigned byte, then shorter first: -1, 0 or 1.
[[nodiscard]] i32 compare(Bytes a, Bytes b);

// ---- Atomics -------------------------------------------------------------

// The memory order of one atomic access, spelled at every use.
enum class MemoryOrder : int {
    relaxed = __ATOMIC_RELAXED,
    acquire = __ATOMIC_ACQUIRE,
    release = __ATOMIC_RELEASE,
    acquire_release = __ATOMIC_ACQ_REL,
    sequential = __ATOMIC_SEQ_CST,
};

// One atomically accessed integer or pointer of at most 8 bytes (wider
// atomics call a library MIR does not link). Constant-initializable:
// `Atomic<u32> word = {0};`. Every member is always inlined so the order is
// a constant at the builtin.
template <typename T>
struct Atomic {
    static_assert(sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4 || sizeof(T) == 8,
                  "atomics are integers or pointers of 1, 2, 4 or 8 bytes");
    T raw;

    [[nodiscard]] __attribute__((always_inline)) T load(MemoryOrder order) const {
        return __atomic_load_n(&raw, static_cast<int>(order));
    }
    __attribute__((always_inline)) void store(T value, MemoryOrder order) {
        __atomic_store_n(&raw, value, static_cast<int>(order));
    }
    [[nodiscard]] __attribute__((always_inline)) T exchange(T value, MemoryOrder order) {
        return __atomic_exchange_n(&raw, value, static_cast<int>(order));
    }
    // Strong compare-exchange. On failure `expected` receives the current value.
    [[nodiscard]] __attribute__((always_inline)) bool compare_exchange(T& expected, T desired, MemoryOrder success_order, MemoryOrder failure_order) {
        return __atomic_compare_exchange_n(&raw, &expected, desired, false, static_cast<int>(success_order), static_cast<int>(failure_order));
    }
    __attribute__((always_inline)) T fetch_add(T value, MemoryOrder order) {
        return __atomic_fetch_add(&raw, value, static_cast<int>(order));
    }
    __attribute__((always_inline)) T fetch_sub(T value, MemoryOrder order) {
        return __atomic_fetch_sub(&raw, value, static_cast<int>(order));
    }
    __attribute__((always_inline)) T fetch_or(T value, MemoryOrder order) {
        return __atomic_fetch_or(&raw, value, static_cast<int>(order));
    }
    __attribute__((always_inline)) T fetch_and(T value, MemoryOrder order) {
        return __atomic_fetch_and(&raw, value, static_cast<int>(order));
    }
    __attribute__((always_inline)) T fetch_xor(T value, MemoryOrder order) {
        return __atomic_fetch_xor(&raw, value, static_cast<int>(order));
    }
};

// A fence between threads, and one between a thread and a signal handler on it.
__attribute__((always_inline)) inline void thread_fence(MemoryOrder order) {
    __atomic_thread_fence(static_cast<int>(order));
}
__attribute__((always_inline)) inline void signal_fence(MemoryOrder order) {
    __atomic_signal_fence(static_cast<int>(order));
}

// ---- In-memory table hash ------------------------------------------------

// A 64-bit hash of `bytes` for in-memory tables: fixed constants, built on
// 64-by-64-to-128-bit multiplication, the same value on every host. It is
// frozen: its algorithm and constants are part of every stored format that
// holds a table hash (amendment interfaces-7), so a stored table hash stays
// valid; changing them is a format version change. It is not an identity;
// `hash::identity` is the only identity function of MIR.
[[nodiscard]] u64 table_hash(Bytes bytes);

// The same hash of one 64-bit value, for keys that are already integers.
[[nodiscard]] u64 table_hash_u64(u64 value);

} // namespace mir::core
