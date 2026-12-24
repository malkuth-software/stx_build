// MIR.Core module 7, `hash`: the 256-bit (eight-lane) instantiations of the
// BLAKE3 kernels of hash_blake3.hpp, x86-64 only (AArch64 has no 256-bit
// level and does not compile this file). Declared in hash.cpp, which calls
// them only at Level::vector256.
//
// Each wrapper carries the target attribute and the kernel template is
// force-inlined into it, so AVX2 instructions appear inside these two
// functions only; the file is compiled with the baseline flags, so any
// out-of-line copy of an inline function it emits is baseline code.

#include "hash_blake3.hpp"

#if !defined(__x86_64__) && !defined(_M_X64)
#error "hash_avx2.cpp is compiled on x86-64 only"
#endif

namespace mir::core::blake3 {

__attribute__((target("avx2,fma,bmi,bmi2,f16c"))) void hash_chunks_256(const u8* input, u64 counter, ChainingValue* out) {
    hash_chunks_kernel<simd::Tier256>(input, counter, out);
}

__attribute__((target("avx2,fma,bmi,bmi2,f16c"))) void hash_parents_256(const ChainingValue* children, ChainingValue* out) {
    hash_parents_kernel<simd::Tier256>(children, out);
}

} // namespace mir::core::blake3
