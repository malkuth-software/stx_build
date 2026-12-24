#pragma once

// MIR.Core module 5, `text`: byte-string ordering, equality and search;
// UTF-8 validation, decoding and encoding (RFC 3629); formatting of bytes and
// integers into caller-owned storage; parsing of 64-bit integers in bases 2,
// 8, 10 and 16. Every function is a pure function of its arguments and of the
// bytes they borrow: no allocation, no state, the same result on every host.
// Nothing here retains a borrow past the call except `Writer`, whose storage
// the caller owns.

#include "mir/core/base.hpp"

namespace mir::core {

// A borrowed run of bytes. No encoding is implied; the functions that need
// UTF-8 say so. Its lifetime is that of the storage it borrows.
using Text = Bytes;

// ---- Ordering, equality, search -------------------------------------------

// Lexicographic by unsigned byte, then shorter first: -1, 0 or 1. Identical
// to base's `compare` on the same arguments.
[[nodiscard]] i32 text_compare(Text a, Text b);          // as base::compare
// Same count and same bytes. Identical to base's `equal`.
[[nodiscard]] bool text_equal(Text a, Text b);           // as base::equal
// True when the first `prefix.count` bytes of `text` are `prefix`; an empty
// prefix is a prefix of every text, a prefix longer than `text` of none.
[[nodiscard]] bool starts_with(Text text, Text prefix);
// True when the last `suffix.count` bytes of `text` are `suffix`; an empty
// suffix is a suffix of every text, a suffix longer than `text` of none.
[[nodiscard]] bool ends_with(Text text, Text suffix);
// Index of the first occurrence, or text.count when absent. An empty needle is found at 0.
// `find_byte` reads `text` eight bytes at a time and never reads outside it.
[[nodiscard]] usize find_byte(Text text, u8 value);
// A needle longer than `text` is absent. Worst-case time is
// O((text.count - needle.count + 1) * needle.count): each occurrence of the
// needle's first byte is followed by one comparison of the rest. `text` and
// `needle` may overlap.
[[nodiscard]] usize find(Text text, Text needle);

// ---- UTF-8 ------------------------------------------------------------------

// UTF-8 (RFC 3629): no overlong forms, no surrogates, nothing above U+10FFFF.
// True when all of `text` is a sequence of well-formed scalar encodings (the
// empty text included). Time is one table lookup pair per byte, whatever the
// input; the text is read to the end even after it is known to be ill-formed.
[[nodiscard]] bool utf8_valid(Text text);
struct Scalar { u32 value; u32 length; };                 // length 1..4
// Decodes the scalar value at the start of `text`; `invalid` (and length 0) for an
// ill-formed or truncated sequence, `limit` for an empty text.
// On failure `value` is {0, 0}. Reads at most four bytes; bytes after the
// first scalar are not examined, so a well-formed prefix decodes whatever
// follows it. A sequence `utf8_valid` accepts is the concatenation of the
// encodings `utf8_decode` steps through.
[[nodiscard]] Result<Scalar> utf8_decode(Text text);
// Writes the encoding of `value` at the start of `into` and returns its length;
// `invalid` for a surrogate or a value above U+10FFFF, `limit` if `into` is too short
// (nothing written then).
// `invalid` takes precedence over `limit`; on either failure `into` is
// unchanged and the value is 0. Bytes of `into` past the length are unchanged.
[[nodiscard]] Result<u32> utf8_encode(u32 value, MutableBytes into);

// ---- Integer parsing --------------------------------------------------------

// The radix of a parse. A value outside these four is a defect of the caller
// and traps (Fault::invariant).
enum class Base : u8 { binary = 2, octal = 8, decimal = 10, hexadecimal = 16 };
// Parses all of `text` as digits of `base`, with no sign, prefix or space. An apostrophe
// between two digits is a separator and is ignored; a leading, trailing or doubled
// apostrophe, an empty text, or any other byte is `invalid`; a value above the maximum is
// `limit`. Hexadecimal digits are accepted in both cases.
// Leading zeros are digits like any other and never cause `limit`. An
// ill-formed text is `invalid` whatever its magnitude: the whole text is
// validated, and `limit` is reported only for a well-formed text whose value
// exceeds 2^64 - 1. On failure the value is 0.
[[nodiscard]] Result<u64> parse_unsigned(Text text, Base base);
// As parse_unsigned with one optional leading '-' or '+'; the range is that of i64,
// so "-9223372036854775808" parses and "9223372036854775808" is `limit`.
// A sign alone, a second sign, or a sign after a digit is `invalid`; "-0"
// is 0. On failure the value is 0.
[[nodiscard]] Result<i64> parse_signed(Text text, Base base);

// ---- Formatting -------------------------------------------------------------

// Formats into storage the caller owns. Each operation appends as much as fits; once any
// byte did not fit, `truncated` is set and stays set, and later appends write nothing.
// `written()` is the bytes produced so far, which stay valid while the storage does.
//
// Invariant: length <= storage.count (every operation traps otherwise). The
// output of a sequence of appends is the longest prefix of their
// concatenation that fits, so a value cut by the end of storage leaves its
// leading bytes. An append of zero bytes never sets `truncated`. Bytes of
// `storage` past `length` are never written. The text appended by `bytes` may
// lie anywhere, inside `storage` included.
struct Writer {
    MutableBytes storage;
    usize length;
    bool truncated;

    void bytes(Text text);
    void byte(u8 value);
    // The shortest decimal digits of `value` ("0" for zero).
    void unsigned_decimal(u64 value);
    // A '-' for a negative value, then the decimal digits of its magnitude
    // ("-9223372036854775808" for the smallest).
    void signed_decimal(i64 value);
    // At least `width` digits (0 for none), padded on the left with `fill` ('0' or ' ');
    // lower-case digits; no prefix.
    // Zero is "0" at width 0 and 1. `fill` other than '0' or ' ' traps.
    void hexadecimal(u64 value, u32 width, u8 fill);
    // As `hexadecimal`, in decimal.
    void decimal_padded(u64 value, u32 width, u8 fill);
    [[nodiscard]] Text written() const;
};
// A writer at the start of `storage`, empty and not truncated.
[[nodiscard]] Writer writer_over(MutableBytes storage);

} // namespace mir::core
