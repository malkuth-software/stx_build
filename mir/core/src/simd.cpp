// MIR.Core module 6, `simd`: detection of the hardware level, the
// process-wide selection, and the dispatch of the kernels to the scalar and
// 128-bit instantiations here and the 256-bit ones of simd_avx2.cpp.

#include "mir/core/simd.hpp"

#include "mir/core/os.hpp"
#include "mir/core/simd_tiers.hpp"

#if defined(__x86_64__) || defined(_M_X64)
#define MIR_SIMD_X86_64 1
#elif defined(__aarch64__) || defined(_M_ARM64)
#define MIR_SIMD_AARCH64 1
#else
#error "MIR runs on x86-64 and AArch64 only"
#endif

#if defined(MIR_SIMD_X86_64)

// Defined in simd_x86_64.S, for the System V and the Windows conventions.
extern "C" {

// Executes CPUID with EAX = leaf and ECX = subleaf and stores EAX, EBX, ECX
// and EDX, in that order, into out4[0..3].
__attribute__((visibility("hidden"))) void mir_simd_cpuid(mir::core::u32 leaf, mir::core::u32 subleaf, mir::core::u32* out4);

// Executes XGETBV with ECX = index and returns EDX:EAX. Only when CPUID
// leaf 1 reports OSXSAVE; otherwise the instruction is undefined.
__attribute__((visibility("hidden"))) mir::core::u64 mir_simd_xgetbv(mir::core::u32 index);

} // extern "C"

#endif

namespace mir::core::simd {

#if defined(MIR_SIMD_X86_64)

// The 256-bit instantiations of the kernels of simd_tiers.hpp, defined in
// simd_avx2.cpp inside functions marked target("avx2,fma,bmi,bmi2,f16c").
// Called only at Level::vector256, which exists only when hardware_level()
// reports it. The signatures here and there must agree; the mangled names
// carry the parameter types, so a mismatch fails at the link.
usize first_difference_256(const u8* a, const u8* b, usize count);
usize first_byte_256(const u8* bytes, usize count, u8 value);
usize first_in_range_256(const u8* bytes, usize count, u8 low, u8 high);
u64 mask_equal_256(const u8* block, u8 value);
u64 mask_in_range_256(const u8* block, u8 low, u8 high);

#endif

namespace {

// The process's level: 0 until the first selected_level() publishes
// level + 1. Owned by selected_level(); never reset.
constinit Atomic<u8> selection = {0};

#if defined(MIR_SIMD_X86_64)

// The hardware level for the `_at` functions: 0 until computed, then
// level + 1. Racing writers store the same value, so relaxed order suffices.
constinit Atomic<u8> hardware_memo = {0};

// CPUID leaf 1, ECX: FMA (12), OSXSAVE (27), AVX (28), F16C (29).
constexpr u32 leaf1_ecx_required = (1u << 12) | (1u << 27) | (1u << 28) | (1u << 29);
// CPUID leaf 7 subleaf 0, EBX: BMI1 (3), AVX2 (5), BMI2 (8).
constexpr u32 leaf7_ebx_required = (1u << 3) | (1u << 5) | (1u << 8);
// XCR0: SSE state (1) and AVX state (2), saved by the operating system.
constexpr u64 xcr0_required = (1u << 1) | (1u << 2);

// The positions of the registers in mir_simd_cpuid's output.
constexpr usize cpuid_eax = 0;
constexpr usize cpuid_ebx = 1;
constexpr usize cpuid_ecx = 2;

[[nodiscard]] Level detect_x86_64() {
    u32 registers[4] = {0, 0, 0, 0};
    mir_simd_cpuid(0, 0, registers);
    u32 highest_leaf = registers[cpuid_eax];
    if (highest_leaf < 7) {
        return Level::vector128;
    }
    mir_simd_cpuid(1, 0, registers);
    u32 leaf1_ecx = registers[cpuid_ecx];
    if ((leaf1_ecx & leaf1_ecx_required) != leaf1_ecx_required) {
        return Level::vector128;
    }
    // OSXSAVE is set, so XGETBV is defined.
    u64 xcr0 = mir_simd_xgetbv(0);
    if ((xcr0 & xcr0_required) != xcr0_required) {
        return Level::vector128;
    }
    mir_simd_cpuid(7, 0, registers);
    u32 leaf7_ebx = registers[cpuid_ebx];
    if ((leaf7_ebx & leaf7_ebx_required) != leaf7_ebx_required) {
        return Level::vector128;
    }
    return Level::vector256;
}

#endif

// hardware_level(), detected once per process for the `_at` functions.
[[nodiscard]] Level hardware_ceiling() {
#if defined(MIR_SIMD_X86_64)
    u8 memo = hardware_memo.load(MemoryOrder::relaxed);
    if (memo != 0) {
        Level remembered = static_cast<Level>(memo - 1);
        return remembered;
    }
    Level detected = detect_x86_64();
    hardware_memo.store(static_cast<u8>(static_cast<u8>(detected) + 1), MemoryOrder::relaxed);
    return detected;
#else
    return Level::vector128;
#endif
}

// The level MIR_SIMD names, or `otherwise` when it is unset, longer than any
// spelling, unreadable or not one of level_name's spellings.
[[nodiscard]] Level requested_level(Level otherwise) {
    u8 storage[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    MutableBytes into = {storage, sizeof(storage)};
    Result<usize> read = os::environment(literal("MIR_SIMD"), into);
    if (read.status != Status::ok) {
        return otherwise;
    }
    Bytes value = {storage, read.value};
    const Level levels[3] = {Level::scalar, Level::vector128, Level::vector256};
    for (usize index = 0; index != 3; ++index) {
        Level level = levels[index];
        if (core::equal(value, level_name(level))) {
            return level;
        }
    }
    return otherwise;
}

// ---- Dispatch: one switch per call, outside every loop -------------------
//
// `level` is at most hardware_ceiling(). On AArch64 vector256 never reaches
// these: the callers lower it to vector128 first.

[[nodiscard]] usize run_first_difference(Level level, const u8* a, const u8* b, usize count) {
    switch (level) {
    case Level::scalar:
        return first_difference_kernel<TierScalar>(a, b, count);
    case Level::vector128:
        return first_difference_kernel<Tier128>(a, b, count);
    case Level::vector256:
#if defined(MIR_SIMD_X86_64)
        return first_difference_256(a, b, count);
#else
        break;
#endif
    }
    trap(Fault::unreachable, MIR_SITE);
}

[[nodiscard]] usize run_first_byte(Level level, const u8* bytes, usize count, u8 value) {
    switch (level) {
    case Level::scalar:
        return first_byte_kernel<TierScalar>(bytes, count, value);
    case Level::vector128:
        return first_byte_kernel<Tier128>(bytes, count, value);
    case Level::vector256:
#if defined(MIR_SIMD_X86_64)
        return first_byte_256(bytes, count, value);
#else
        break;
#endif
    }
    trap(Fault::unreachable, MIR_SITE);
}

[[nodiscard]] usize run_first_in_range(Level level, const u8* bytes, usize count, u8 low, u8 high) {
    switch (level) {
    case Level::scalar:
        return first_in_range_kernel<TierScalar>(bytes, count, low, high);
    case Level::vector128:
        return first_in_range_kernel<Tier128>(bytes, count, low, high);
    case Level::vector256:
#if defined(MIR_SIMD_X86_64)
        return first_in_range_256(bytes, count, low, high);
#else
        break;
#endif
    }
    trap(Fault::unreachable, MIR_SITE);
}

[[nodiscard]] u64 run_mask_equal(Level level, const u8* block, u8 value) {
    switch (level) {
    case Level::scalar:
        return mask_equal_kernel<TierScalar>(block, value);
    case Level::vector128:
        return mask_equal_kernel<Tier128>(block, value);
    case Level::vector256:
#if defined(MIR_SIMD_X86_64)
        return mask_equal_256(block, value);
#else
        break;
#endif
    }
    trap(Fault::unreachable, MIR_SITE);
}

[[nodiscard]] u64 run_mask_in_range(Level level, const u8* block, u8 low, u8 high) {
    switch (level) {
    case Level::scalar:
        return mask_in_range_kernel<TierScalar>(block, low, high);
    case Level::vector128:
        return mask_in_range_kernel<Tier128>(block, low, high);
    case Level::vector256:
#if defined(MIR_SIMD_X86_64)
        return mask_in_range_256(block, low, high);
#else
        break;
#endif
    }
    trap(Fault::unreachable, MIR_SITE);
}

} // namespace

// ---- Levels --------------------------------------------------------------

Level hardware_level() {
#if defined(MIR_SIMD_X86_64)
    Level detected = detect_x86_64();
    return detected;
#else
    return Level::vector128;
#endif
}

Level selected_level() {
    u8 state = selection.load(MemoryOrder::acquire);
    if (state != 0) {
        Level selected = static_cast<Level>(state - 1);
        return selected;
    }
    Level hardware = hardware_ceiling();
    Level chosen = minimum(requested_level(hardware), hardware);
    u8 expected = 0;
    u8 published = static_cast<u8>(static_cast<u8>(chosen) + 1);
    bool first = selection.compare_exchange(expected, published, MemoryOrder::acquire_release, MemoryOrder::acquire);
    if (!first) {
        // Another first call published before this one; it read the same
        // machine and the same environment, so `expected` equals `published`.
        published = expected;
    }
    Level selected = static_cast<Level>(published - 1);
    return selected;
}

Bytes level_name(Level level) {
    switch (level) {
    case Level::scalar:
        return literal("scalar");
    case Level::vector128:
        return literal("128");
    case Level::vector256:
        return literal("256");
    }
    trap(Fault::unreachable, MIR_SITE);
}

// ---- Kernels at the selected level ---------------------------------------

usize first_difference(Bytes a, Bytes b) {
    usize count = minimum(a.count, b.count);
    usize index = run_first_difference(selected_level(), a.data, b.data, count);
    return index;
}

usize first_byte(Bytes bytes, u8 value) {
    usize index = run_first_byte(selected_level(), bytes.data, bytes.count, value);
    return index;
}

usize first_in_range(Bytes bytes, u8 low, u8 high) {
    usize index = run_first_in_range(selected_level(), bytes.data, bytes.count, low, high);
    return index;
}

u64 mask_equal(const u8* block, u8 value) {
    u64 bits = run_mask_equal(selected_level(), block, value);
    return bits;
}

u64 mask_in_range(const u8* block, u8 low, u8 high) {
    u64 bits = run_mask_in_range(selected_level(), block, low, high);
    return bits;
}

// ---- Kernels at an explicit level ----------------------------------------

usize first_difference_at(Level level, Bytes a, Bytes b) {
    Level runnable = minimum(level, hardware_ceiling());
    usize count = minimum(a.count, b.count);
    usize index = run_first_difference(runnable, a.data, b.data, count);
    return index;
}

usize first_byte_at(Level level, Bytes bytes, u8 value) {
    Level runnable = minimum(level, hardware_ceiling());
    usize index = run_first_byte(runnable, bytes.data, bytes.count, value);
    return index;
}

usize first_in_range_at(Level level, Bytes bytes, u8 low, u8 high) {
    Level runnable = minimum(level, hardware_ceiling());
    usize index = run_first_in_range(runnable, bytes.data, bytes.count, low, high);
    return index;
}

u64 mask_equal_at(Level level, const u8* block, u8 value) {
    Level runnable = minimum(level, hardware_ceiling());
    u64 bits = run_mask_equal(runnable, block, value);
    return bits;
}

u64 mask_in_range_at(Level level, const u8* block, u8 low, u8 high) {
    Level runnable = minimum(level, hardware_ceiling());
    u64 bits = run_mask_in_range(runnable, block, low, high);
    return bits;
}

} // namespace mir::core::simd
