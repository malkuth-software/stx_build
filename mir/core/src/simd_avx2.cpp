// MIR.Core module 6, `simd`: the 256-bit instantiations of the kernels of
// simd_tiers.hpp, x86-64 only (AArch64 has no 256-bit level and does not
// compile this file). Declared in simd.cpp, which calls them only at
// Level::vector256.
//
// Each wrapper carries the target attribute and the kernel template is
// force-inlined into it, so AVX2 instructions appear inside these five
// functions only. The file is compiled with the baseline flags like every
// other: any out-of-line copy of an inline function the kernels use (base's
// bit counts, the scalar tier, a kernel template's own body) is baseline
// code, and the linker cannot pick an AVX2 copy for a baseline caller.

#include "mir/core/simd_tiers.hpp"

#if !defined(__x86_64__) && !defined(_M_X64)
#error "simd_avx2.cpp is compiled on x86-64 only"
#endif

namespace mir::core::simd {

__attribute__((target("avx2,fma,bmi,bmi2,f16c"))) usize first_difference_256(const u8* a, const u8* b, usize count) {
    usize index = first_difference_kernel<Tier256>(a, b, count);
    return index;
}

__attribute__((target("avx2,fma,bmi,bmi2,f16c"))) usize first_byte_256(const u8* bytes, usize count, u8 value) {
    usize index = first_byte_kernel<Tier256>(bytes, count, value);
    return index;
}

__attribute__((target("avx2,fma,bmi,bmi2,f16c"))) usize first_in_range_256(const u8* bytes, usize count, u8 low, u8 high) {
    usize index = first_in_range_kernel<Tier256>(bytes, count, low, high);
    return index;
}

__attribute__((target("avx2,fma,bmi,bmi2,f16c"))) u64 mask_equal_256(const u8* block, u8 value) {
    u64 bits = mask_equal_kernel<Tier256>(block, value);
    return bits;
}

__attribute__((target("avx2,fma,bmi,bmi2,f16c"))) u64 mask_in_range_256(const u8* block, u8 low, u8 high) {
    u64 bits = mask_in_range_kernel<Tier256>(block, low, high);
    return bits;
}

} // namespace mir::core::simd
