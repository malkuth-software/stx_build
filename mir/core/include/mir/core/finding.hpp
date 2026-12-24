#pragma once

// MIR.Core module 7a, `finding`: the storable records by which every program
// of MIR reports a finding (a diagnostic) as data and refers to a place in
// source, so that programs numbered below MIR.Front can report findings and a
// reused answer replays them exactly (amendments: the Coordinator's ruling
// and front-1). MIR.Front keeps the catalogue tool, the policy (severities)
// and rendering; nothing here holds a path, a line number or rendered text.
//
// Stored forms are plain little-endian 32-bit words laid out exactly as the
// records below are declared, with no padding, so a program that cannot
// include this header could still read them. An answer that stores positions
// or findings carries a source table (one Identity per source: the content
// identity of its bytes, never a path or an include site) and an origin table
// (OriginRecord rows); stored positions and origins index into the tables of
// the answer that holds them.

#include "mir/core/base.hpp"
#include "mir/core/containers.hpp"
#include "mir/core/hash.hpp"
#include "mir/core/memory.hpp"

namespace mir::core {

// ---- Stored positions and origins ---------------------------------------------------

// A byte offset in one source: `source` indexes the answer's source table.
struct StoredPosition {
    u32 source;
    u32 offset;
};

// `length` bytes from `offset` in one source.
struct StoredRange {
    u32 source;
    u32 offset;
    u32 length;
};

// A row of the answer's origin table, or origin_none.
struct StoredOrigin {
    u32 index;
};

inline constexpr u32 origin_none = 0xffffffffu;

enum class OriginKind : u32 {
    file = 1,            // words: source, offset, length — spelled there in a source
    macro_body = 2,      // words: spelling, expansion — a token of a macro's definition (spelling: the
                         // origin row of the token in the definition) produced by an expansion (expansion:
                         // the origin row of the macro name where it was expanded)
    macro_argument = 3,  // words: spelling, expansion, use — a token of a macro argument (spelling: its own
                         // origin row), produced by the expansion `expansion`, substituted for the parameter
                         // use at origin row `use` in the definition
    imported = 4,        // words: answer[0..3], index — row `index` of the origin table of the answer whose
                         // identity is the 16 bytes answer[0..3] (little-endian words), so that origins of a
                         // reused header's answer compose with the unit's own
};

// One origin-table row: a kind and seven words, unused words zero. 32 bytes.
struct OriginRecord {
    OriginKind kind;
    u32 words[7];
};

static_assert(sizeof(StoredPosition) == 8 && sizeof(StoredRange) == 12 && sizeof(StoredOrigin) == 4, "stored layouts");
static_assert(sizeof(OriginRecord) == 32, "stored layout");

[[nodiscard]] OriginRecord origin_in_file(StoredRange range);
[[nodiscard]] OriginRecord origin_in_macro_body(StoredOrigin spelling, StoredOrigin expansion);
[[nodiscard]] OriginRecord origin_in_macro_argument(StoredOrigin spelling, StoredOrigin expansion, StoredOrigin use);
[[nodiscard]] OriginRecord origin_imported(Identity answer, u32 index);

// ---- Finding identities ----------------------------------------------------------------

// A finding's identity: program p (Program in base.hpp) owns the identities p * 2^24 .. p * 2^24 +
// 2^24 - 1, and its catalogue (MIR.Front's format) names each one. 0 is never an identity.
struct FindingIdentity {
    u32 value;

    [[nodiscard]] constexpr bool operator==(FindingIdentity other) const { return value == other.value; }
    [[nodiscard]] constexpr bool operator!=(FindingIdentity other) const { return value != other.value; }
};

inline constexpr u32 finding_identities_per_program = 1u << 24;

// Identity `index` (below 2^24) of `program`; an index out of range traps at compile time when constant.
[[nodiscard]] constexpr FindingIdentity finding_identity(Program program, u32 index) {
    if (index >= finding_identities_per_program) {
        __builtin_trap();
    }
    FindingIdentity identity = {(static_cast<u32>(program) << 24) | index};
    return identity;
}

[[nodiscard]] constexpr Program finding_program(FindingIdentity identity) {
    return static_cast<Program>(identity.value >> 24);
}

// ---- Finding records -------------------------------------------------------------------

enum class ArgumentKind : u32 {
    text = 1,     // words: text offset, text length (into the set's text pool), 0
    integer = 2,  // words: low 32 bits, high 32 bits of an i64, 0
    name = 3,     // words: text offset, text length, 0 — an identifier or entity name, rendered as a name
    handle = 4,   // words: handle kind, low 32 bits, high 32 bits — an opaque handle that the issuing
                  // program (named by the finding's identity) knows how to print
};

// One argument of a finding; 16 bytes.
struct FindingArgument {
    ArgumentKind kind;
    u32 words[3];
};

inline constexpr u32 finding_none = 0xffffffffu;

// One finding or note; 36 bytes. A main finding has parent finding_none; a note names the row of
// the main finding it belongs to. Arguments, ranges and fixes are contiguous runs of rows of the set.
struct FindingRecord {
    FindingIdentity identity;
    StoredOrigin origin;     // the primary location, or origin_none for a finding with no place
    u32 parent;
    u32 first_argument;
    u32 argument_count;
    u32 first_range;         // highlighted ranges
    u32 range_count;
    u32 first_fix;
    u32 fix_count;
};

// A fix: replace `range` by the text at text_offset, text_length in the set's text pool; 20 bytes.
struct FindingFix {
    StoredRange range;
    u32 text_offset;
    u32 text_length;
};

static_assert(sizeof(FindingArgument) == 16 && sizeof(FindingRecord) == 36 && sizeof(FindingFix) == 20, "stored layouts");

// The findings of one producer's answer, in emission order, and the rows they refer to. Every
// span borrows the storage of the sink or the stored bytes it was made from.
struct FindingSetView {
    Span<const FindingRecord> findings;
    Span<const FindingArgument> arguments;
    Span<const StoredRange> ranges;
    Span<const FindingFix> fixes;
    Bytes text;
};

// ---- The sink ----------------------------------------------------------------------------

// Bounds of one sink, fixed at creation; exceeding one is `limit` with nothing changed.
struct FindingBounds {
    u32 findings;
    u32 arguments;
    u32 ranges;
    u32 fixes;
    u32 text_bytes;
};

struct FindingRowTag {};

// Collects one producer's findings in emission order. Owned by the producer; one thread. A
// finding's arguments, ranges and fixes are added while it is the most recent finding or note
// (`invalid` otherwise), so each run of rows is contiguous.
struct FindingSink {
    Vector<FindingRecord, FindingRowTag> findings;
    Vector<FindingArgument, FindingRowTag> arguments;
    Vector<StoredRange, FindingRowTag> ranges;
    Vector<FindingFix, FindingRowTag> fixes;
    Vector<u8, FindingRowTag> text;

    [[nodiscard]] static Result<FindingSink> create(FindingBounds bounds);

    // Begins a main finding and returns its row.
    [[nodiscard]] Result<u32> add(FindingIdentity identity, StoredOrigin origin);
    // Begins a note of the main finding at row `parent` (`invalid` if that row is a note or absent).
    [[nodiscard]] Result<u32> add_note(u32 parent, FindingIdentity identity, StoredOrigin origin);

    [[nodiscard]] Status argument_text(u32 finding, Bytes text);
    [[nodiscard]] Status argument_integer(u32 finding, i64 value);
    [[nodiscard]] Status argument_name(u32 finding, Bytes name);
    [[nodiscard]] Status argument_handle(u32 finding, u32 handle_kind, u64 value);
    [[nodiscard]] Status range(u32 finding, StoredRange range);
    [[nodiscard]] Status fix(u32 finding, StoredRange range, Bytes replacement);

    [[nodiscard]] FindingSetView view() const;   // valid until the next change or destroy
    void destroy();
};

// ---- The stored form --------------------------------------------------------------------

// A stored set: a header of eight u32 words — the magic 0x444e464d ("MFND" in little-endian bytes),
// the format version 1, and the counts of findings, arguments, ranges, fixes and text bytes, then 0 —
// followed by the five arrays in that order, the text padded with zero bytes to a multiple of four.
inline constexpr u32 finding_set_magic = 0x444e464du;
inline constexpr u32 finding_set_version = 1;

// The exact size of the stored form of `set`; `limit` if it does not fit in 32 bits.
[[nodiscard]] Result<usize> finding_set_bytes(const FindingSetView& set);

// Writes the stored form into `out`, which must hold exactly finding_set_bytes(set) bytes
// (`invalid` otherwise, nothing written).
[[nodiscard]] Status finding_set_store(const FindingSetView& set, MutableBytes out);

// A view of a stored form without copying; `stored` must be 4-aligned and outlive the view.
// `corrupt` for a wrong magic, a count that does not fit the bytes, a run of rows beyond its
// array, a parent that is not an earlier main finding, a text reference beyond the pool, or nonzero
// padding; `unsupported` for another version.
[[nodiscard]] Result<FindingSetView> finding_set_load(Bytes stored);

} // namespace mir::core
