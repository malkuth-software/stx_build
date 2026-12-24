#pragma once

// MIR.Core module 6, `simd`: the process's SIMD level and Core's byte-search
// kernels at every level. The levels are STXlib's (stxlib/simd.hpp): a
// scalar reference; 128 bits, the baseline of both architectures (SSE2 on
// x86-64, NEON on AArch64); and 256 bits, x86-64 only, when the processor
// reports FMA, OSXSAVE, AVX and F16C (CPUID leaf 1, ECX bits 12, 27, 28, 29)
// and AVX2, BMI1 and BMI2 (leaf 7 subleaf 0, EBX bits 5, 3, 8), and the
// operating system saves the SSE and AVX state (XCR0 bits 1 and 2). No level
// uses AVX-512, on any machine.
//
// Every level of every kernel returns the same result for the same input, so
// the level never reaches an output. The tier types and the kernel templates
// these functions instantiate are in simd_tiers.hpp.
//
// The kernels read their inputs only, within the stated extents, at any
// alignment; inputs may overlap. None can fail.

#include "mir/core/base.hpp"

namespace mir::core::simd {

// Ordered: a higher level runs every lower level's code.
enum class Level : u8 {
    scalar = 0,
    vector128 = 1,
    vector256 = 2,
};

// What this machine and operating system support: on x86-64, CPUID and
// XGETBV executed on each call (CPUID serializes; call it rarely); on
// AArch64, always vector128. A pure function of the machine.
[[nodiscard]] Level hardware_level();

// The level of the process: hardware_level(), lowered to the level named by
// the environment variable MIR_SIMD when it is set to one of level_name's
// spellings (an unset, unreadable or unrecognised value is ignored; a level
// above the hardware's is lowered to it). Fixed at the first call, process
// wide; concurrent first calls compute and return the same value.
[[nodiscard]] Level selected_level();

// "scalar", "128" or "256": the spellings MIR_SIMD accepts. The bytes are a
// string literal's, with static storage.
[[nodiscard]] Bytes level_name(Level level);

// Index of the first differing byte within the first
// minimum(a.count, b.count) bytes, or that minimum.
[[nodiscard]] usize first_difference(Bytes a, Bytes b);

// Index of the first byte equal to `value`, or bytes.count.
[[nodiscard]] usize first_byte(Bytes bytes, u8 value);

// Index of the first byte b with low <= b <= high (unsigned), or
// bytes.count; low > high finds nothing.
[[nodiscard]] usize first_in_range(Bytes bytes, u8 low, u8 high);

// Bit i set when block[i] == value (or low <= block[i] <= high), for the 64
// bytes at `block`, which must all be readable; mask_in_range is zero when
// low > high.
[[nodiscard]] u64 mask_equal(const u8* block, u8 value);
[[nodiscard]] u64 mask_in_range(const u8* block, u8 low, u8 high);

// The same kernels at an explicit level, for tests and for `hash`; a level
// above hardware_level() is lowered to it (on AArch64, vector256 runs as
// vector128). The hardware level is detected once for these and remembered.
[[nodiscard]] usize first_difference_at(Level level, Bytes a, Bytes b);
[[nodiscard]] usize first_byte_at(Level level, Bytes bytes, u8 value);
[[nodiscard]] usize first_in_range_at(Level level, Bytes bytes, u8 low, u8 high);
[[nodiscard]] u64 mask_equal_at(Level level, const u8* block, u8 value);
[[nodiscard]] u64 mask_in_range_at(Level level, const u8* block, u8 low, u8 high);

} // namespace mir::core::simd
