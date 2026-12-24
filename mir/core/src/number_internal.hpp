#pragma once

// Private to MIR.Core's `number` sources: the format table, the unpacked
// form of an operand and the one rounding routine, defined in
// number_float.cpp, for any later number source (literal conversion, held
// for now) to round through the same code as arithmetic. Nothing outside
// src/number_* includes this header.

#include "mir/core/number.hpp"

namespace mir::core::number_internal {

// One row per format. `precision` counts the integer bit. The encoding is
// sign | biased exponent << exponent_shift | significand field, where the
// field is `stored_mask` wide: the fraction alone for the interchange
// formats (integer bit implicit, `implicit_bit`), the integer bit and the
// fraction for x87 (`explicit_bit` marks the integer bit).
struct FormatParameters {
    u32 precision;
    u32 width;
    u32 exponent_shift;
    u32 exponent_all_ones;
    i32 bias;
    u128 stored_mask;
    u128 implicit_bit;
    u128 explicit_bit;
};

// The row of `format`; a value outside the enumeration traps.
[[nodiscard]] const FormatParameters& format_parameters(FloatFormat format);

enum class Kind : u8 { zero, finite, infinity, nan, invalid };

// A decoded operand. finite: value = significand * 2^(exponent - 127) with
// bit 127 of the significand set. nan: the fraction left-aligned so that
// the quiet bit is bit 127; `signaling` when it was clear. invalid: an x87
// invalid encoding (unnormal, pseudo-NaN, pseudo-infinity, and a
// pseudo-denormal under X87Noncanonical::invalid_operand); under
// pseudo_denormal_value a pseudo-denormal decodes as the finite value it
// denotes. zero and infinity carry only the sign.
struct Unpacked {
    Kind kind;
    bool negative;
    bool signaling;
    i32 exponent;
    u128 significand;
};

// Traps for a format outside the enumeration or bits above its width.
[[nodiscard]] Unpacked decode(Float a, X87Noncanonical noncanonical);

// Rounds the value significand * 2^(exponent - 127) into `format` and
// encodes it, with the flags of IEEE 754-2019 section 7: `significand` has
// bit 127 set and any sticky information folded into bits below the
// format's rounding position (bit 0 suffices). Overflow gives the mode's
// infinity or largest finite value with overflow and inexact; a result
// below 2^emin is rounded on the subnormal grid and raises underflow when
// tiny (by rules.tininess) and inexact. Any i32 exponent is accepted.
[[nodiscard]] FloatResult round_pack(FloatFormat format, bool negative, i32 exponent, u128 significand, Rounding rounding,
                                     const FloatRules& rules);

} // namespace mir::core::number_internal
