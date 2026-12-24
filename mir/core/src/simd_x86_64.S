// MIR.Core module 6, `simd`: the two routines through which simd.cpp reads
// the processor identification (CPUID) and the extended control register
// XCR0 (XGETBV). Assembled on x86-64 only, for the System V convention
// (Linux, macOS) and, under the predefined _WIN32, the Windows x64
// convention. AT&T syntax for the integrated assembler.
//
//   void mir_simd_cpuid(u32 leaf, u32 subleaf, u32* out4)
//       out4[0..3] = EAX, EBX, ECX, EDX of CPUID(EAX = leaf, ECX = subleaf)
//   u64 mir_simd_xgetbv(u32 index)
//       EDX:EAX of XGETBV(ECX = index)
//
// Both are leaves without a frame or stack use. They touch only RAX, RCX,
// RDX, R8 to R11 (volatile in both conventions) and RBX, which CPUID
// overwrites and both conventions make callee-saved: it is kept in R10 and
// restored before the first store, so no instruction that can fault runs
// with RBX changed.

#if !defined(__x86_64__) && !defined(_M_X64)
#error "simd_x86_64.S is assembled on x86-64 only"
#endif

#if defined(__ELF__)
#define MIR_FUNCTION_BEGIN(name) .globl name; .hidden name; .type name, @function; name:
#define MIR_FUNCTION_END(name) .size name, . - name
#elif defined(__APPLE__)
#define MIR_FUNCTION_BEGIN(name) .globl _##name; .private_extern _##name; _##name:
#define MIR_FUNCTION_END(name)
#elif defined(_WIN32)
#define MIR_FUNCTION_BEGIN(name) .globl name; .def name; .scl 2; .type 32; .endef; name:
#define MIR_FUNCTION_END(name)
#else
#error "simd_x86_64.S knows the ELF, Mach-O and COFF object formats only"
#endif

    .text

    .p2align 4
MIR_FUNCTION_BEGIN(mir_simd_cpuid)
#if defined(_WIN32)
    movl %ecx, %eax
    movl %edx, %ecx
    movq %r8, %r11
#else
    movl %edi, %eax
    movl %esi, %ecx
    movq %rdx, %r11
#endif
    movq %rbx, %r10
    cpuid
    movl %ebx, %r9d
    movq %r10, %rbx
    movl %eax, 0(%r11)
    movl %r9d, 4(%r11)
    movl %ecx, 8(%r11)
    movl %edx, 12(%r11)
    ret
MIR_FUNCTION_END(mir_simd_cpuid)

    .p2align 4
MIR_FUNCTION_BEGIN(mir_simd_xgetbv)
#if !defined(_WIN32)
    movl %edi, %ecx
#endif
    xgetbv
    shlq $32, %rdx
    orq %rdx, %rax
    ret
MIR_FUNCTION_END(mir_simd_xgetbv)

#if defined(__linux__)
    .section .note.GNU-stack,"",@progbits
#endif
