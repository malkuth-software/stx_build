#pragma once

// MIR.Core module 7, `hash`: the content hash of MIR and the identities built
// on it. Every identity in MIR (of a chunk, a declaration, an object, a cache
// entry, a build step) is produced by `identity` or `IdentityBuilder`, so
// that the algorithm is replaced in one place; an identity is a persistent
// format, the same 16 bytes for the same canonical bytes on every host, SIMD
// level and thread count.
//
// The algorithm is BLAKE3 in its unkeyed mode, 32-byte output (O'Connor,
// Aumasson, Neves and Wilcox-O'Hearn, "BLAKE3: one function, fast
// everywhere", 2020). Nothing in these declarations depends on it except the
// three constants below, which name its chunk, block and tree depth: the
// state of a Hasher is an opaque byte array whose layout is private to
// src/hash.cpp, so another algorithm changes only the sources and the
// vector tests. `table_hash` (in base) is the separate in-memory table hash;
// it is never stored.
//
// Nothing here can fail; inputs are only read, at any alignment, and may
// overlap anything.

#include "mir/core/base.hpp"
#include "mir/core/simd.hpp"

namespace mir::core {

// A 32-byte hash output.
struct Digest {
    u8 bytes[32];

    [[nodiscard]] bool operator==(const Digest& other) const { return __builtin_memcmp(bytes, other.bytes, sizeof(bytes)) == 0; }
    [[nodiscard]] bool operator!=(const Digest& other) const { return __builtin_memcmp(bytes, other.bytes, sizeof(bytes)) != 0; }
};

// The first 16 bytes of a digest: the identity of a canonical byte form.
// Ordered lexicographically by unsigned byte.
struct Identity {
    u8 bytes[16];

    [[nodiscard]] bool operator==(const Identity& other) const { return __builtin_memcmp(bytes, other.bytes, sizeof(bytes)) == 0; }
    [[nodiscard]] bool operator!=(const Identity& other) const { return __builtin_memcmp(bytes, other.bytes, sizeof(bytes)) != 0; }
    [[nodiscard]] bool operator<(const Identity& other) const { return __builtin_memcmp(bytes, other.bytes, sizeof(bytes)) < 0; }
};

inline constexpr usize hash_chunk_bytes = 1024;
inline constexpr usize hash_block_bytes = 64;
inline constexpr u32 hash_stack_depth = 54;   // 2^54 chunks bound any input below 2^64 bytes

// The bytes of a Hasher's state. Room for BLAKE3's (a 128-byte head and
// hash_stack_depth chaining values of 32 bytes) and for any successor.
inline constexpr usize hasher_state_bytes = 2048;

// The incremental hasher. A plain record: copyable by bytes, so a prefix's
// state can be kept and continued. One thread at a time. Before `begin` its
// state is indeterminate and only `begin` and `begin_at` may be called.
struct Hasher {
    // Layout private to src/hash.cpp: the current chunk (chaining value,
    // block buffer, block length, blocks compressed, chunk counter), the
    // chaining-value stack and its depth, and the simd::Level fixed at begin.
    alignas(16) u8 state[hasher_state_bytes];

    // Starts the unkeyed mode at simd::selected_level(), discarding any
    // earlier state.
    void begin();

    // As begin, at `level` lowered to simd::hardware_level() (which executes
    // CPUID on x86-64: for tests, not per hash). Every level gives the same
    // digest.
    void begin_at(simd::Level level);

    // Appends `bytes` to the input.
    void update(Bytes bytes);

    // The digest of everything appended since begin. Does not change the
    // state: update may continue.
    [[nodiscard]] Digest finish() const;
};

[[nodiscard]] Digest digest(Bytes bytes);
[[nodiscard]] Digest digest_at(simd::Level level, Bytes bytes);

// The kind byte that begins every identity's input, so that two kinds of stored object never
// share an identity. The kind space is allotted by program (amendment interfaces-7): program p
// (Program in base.hpp) owns the eight kinds 8p .. 8p + 7, made by identity_kind; kinds 0 to 7 are
// Core's, and 0 is never used. A program that needs more than eight asks Core, which owns this
// table. The values are part of every stored format and never change once used.
enum class IdentityKind : u8 {};

inline constexpr u32 identity_kinds_per_program = 8;

// Kind `index` (0..7) of `program`; an index outside 0..7 traps at compile time when constant.
[[nodiscard]] constexpr IdentityKind identity_kind(Program program, u32 index) {
    if (index >= identity_kinds_per_program) {
        __builtin_trap();
    }
    u32 value = static_cast<u32>(program) * identity_kinds_per_program + index;
    return static_cast<IdentityKind>(value);
}

// Core's own kinds.
inline constexpr IdentityKind identity_kind_test = static_cast<IdentityKind>(7);   // tests only; never stored

// identity(kind, bytes) == the first 16 bytes of digest(kind byte followed by bytes).
[[nodiscard]] Identity identity(IdentityKind kind, Bytes bytes);

// The same identity built from several pieces, for canonical forms written in parts:
// begin(kind), update(...)*, finish() gives identity(kind, concatenation of the pieces).
struct IdentityBuilder {
    Hasher hasher;

    void begin(IdentityKind kind);
    void update(Bytes bytes);
    [[nodiscard]] Identity finish() const;
};

} // namespace mir::core
