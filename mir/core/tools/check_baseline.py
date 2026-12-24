#!/usr/bin/env python3
"""The baseline instruction check of MIR.Core.

No instruction a build emits may lie outside the compilation-wide baseline
(SSE2 on x86-64; Armv8.0-A with Advanced SIMD and floating point, x18
reserved, on AArch64), except in the functions this program's exception
tables name. The build host has AVX-512, so this check on emitted code is the
only guard against a leak; it runs on every build, on the build host, never
on the laptop.

Run over a build's objects:

    python3 mir/core/tools/check_baseline.py --arch x86_64 --objdump <seed>/bin/llvm-objdump <object>...

Run the cases in check_baseline_cases/ (each is compiled with the seed for the
architecture its header names, then checked; both architectures from one
host):

    python3 mir/core/tools/check_baseline.py --objdump <seed>/bin/llvm-objdump --cc <seed>/bin/clang --self-test mir/core/tools/check_baseline_cases

Exit status: 0 when nothing is outside the baseline (or every case behaved as
its header says), 1 when something is (or a case did not), 2 when the
program could not do its work (bad arguments, objdump or the compiler
failed).

Disassembly. Each object is disassembled with `llvm-objdump -d -C`; on
x86-64 with `--x86-asm-syntax=intel` and the raw bytes kept, so that VEX
(0xc4, 0xc5), EVEX (0x62) and XOP (0x8f) encodings are recognised from the
first opcode byte after the legacy and REX prefixes rather than from the
text; on AArch64 with `--no-show-raw-insn`. Every instruction is attributed
to the nearest preceding symbol label, which is the enclosing function.
`-C` demangles with LLVM's own demangler (the one llvm-cxxfilt uses), so the
exception tables name functions by their demangled qualified name, the text
before the parameter list, compared exactly; a leading underscore (Mach-O's
C names) is also tried. No prefix matching is done, except the one stated
pattern of the outline-atomics helpers.

Completeness. x86-64 is checked against an allow-list: the closed list of
mnemonics below, transcribed from the Intel SDM's instruction tables for the
x86-64 general-purpose base (the v1 level: no LAHF/SAHF, CMPXCHG16B, BMI1,
BMI2, LZCNT, POPCNT, ADX, MOVBE, CRC32, AES, PCLMUL, SHA or RDRAND), x87, SSE
and SSE2. Anything not listed is reported, so a missing entry produces a
report to review, never a silent pass; on top of that the register and
encoding rules reject ymm, zmm, k, mm and xmm16-31 registers, `{...}`
decorations and VEX/EVEX/XOP encodings wherever the exception does not
allow them. AArch64 is checked against a deny-list (the piece permits it):
the A64 instruction set of Armv8.0-A with Advanced SIMD and floating point
is the whole of the 8.0 instruction set less its optional CRC32 and
cryptographic instructions, and every later extension (FEAT_* of the Arm
ARM, through Armv8.9 and the SVE/SME families) adds new mnemonics, new
register classes, or new operand forms of existing mnemonics. The program
lists the mnemonics of every such extension a compiler can emit for C and
C++, and recognises the register classes (z, p, ffr, za) and operand forms
(FP16 h registers and .4h/.8h arrangements on floating-point mnemonics,
general-register CSSC forms) that need no new mnemonic. Its residual risk is
an extension it does not list; the AArch64 cases include one per class.
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile

# ---- x86-64: the baseline allow-list -----------------------------------------

# Condition codes as LLVM prints them, with the aliases other spellings use.
X86_CONDITIONS = [
    "o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g",
    "c", "nc", "nae", "nb", "z", "nz", "na", "nbe", "pe", "po", "nge", "nl", "ng", "nle",
]

X86_GENERAL = {
    # Data movement
    "mov", "movabs", "movsx", "movsxd", "movzx", "xchg", "cmpxchg", "cmpxchg8b", "xadd", "bswap",
    "push", "pop", "pushf", "pushfq", "popf", "popfq", "lea", "xlat", "xlatb",
    "cbw", "cwde", "cdqe", "cwd", "cdq", "cqo",
    # String operations (with rep prefixes printed separately)
    "movsb", "movsw", "movsd", "movsq", "stosb", "stosw", "stosd", "stosq",
    "lodsb", "lodsw", "lodsd", "lodsq", "scasb", "scasw", "scasd", "scasq",
    "cmpsb", "cmpsw", "cmpsd", "cmpsq",
    # Arithmetic and logic
    "add", "adc", "sub", "sbb", "imul", "mul", "idiv", "div", "inc", "dec", "neg", "cmp",
    "and", "or", "xor", "not", "test",
    "sal", "shl", "sar", "shr", "rol", "ror", "rcl", "rcr", "shld", "shrd",
    "bt", "bts", "btr", "btc", "bsf", "bsr",
    # Control transfer
    "jmp", "call", "ret", "jrcxz", "jecxz", "loop", "loope", "loopne", "loopz", "loopnz",
    "enter", "leave", "int3", "int", "ud2", "ud1", "ud0", "hlt", "syscall",
    # Flags and no-operations
    "clc", "stc", "cmc", "cld", "std", "nop", "endbr64",
    # Cache control and ordering of SSE and SSE2
    "lfence", "mfence", "sfence", "clflush", "prefetcht0", "prefetcht1", "prefetcht2", "prefetchnta",
    "movnti", "pause",
}
X86_GENERAL |= {"j" + c for c in X86_CONDITIONS}
X86_GENERAL |= {"set" + c for c in X86_CONDITIONS}
X86_GENERAL |= {"cmov" + c for c in X86_CONDITIONS}

X86_X87 = {
    "f2xm1", "fabs", "fadd", "faddp", "fiadd", "fbld", "fbstp", "fchs", "fclex", "fnclex",
    "fcmovb", "fcmove", "fcmovbe", "fcmovu", "fcmovnb", "fcmovne", "fcmovnbe", "fcmovnu",
    "fcom", "fcomp", "fcompp", "fcomi", "fcomip", "fcompi", "fucomi", "fucomip", "fucompi",
    "fcos", "fdecstp", "fdiv", "fdivp", "fidiv", "fdivr", "fdivrp", "fidivr", "ffree", "ffreep",
    "ficom", "ficomp", "fild", "fincstp", "finit", "fninit", "fist", "fistp",
    "fld", "fld1", "fldl2t", "fldl2e", "fldpi", "fldlg2", "fldln2", "fldz", "fldcw", "fldenv",
    "fmul", "fmulp", "fimul", "fnop", "fpatan", "fprem", "fprem1", "fptan", "frndint", "frstor",
    "fsave", "fnsave", "fscale", "fsin", "fsincos", "fsqrt", "fst", "fstp", "fstcw", "fnstcw",
    "fstenv", "fnstenv", "fstsw", "fnstsw", "fsub", "fsubp", "fisub", "fsubr", "fsubrp", "fisubr",
    "ftst", "fucom", "fucomp", "fucompp", "fwait", "wait", "fxam", "fxch", "fxtract", "fyl2x",
    "fyl2xp1", "fxsave", "fxrstor", "fxsave64", "fxrstor64",
}

# The SSE and SSE2 instructions on xmm registers (their MMX-register forms
# are rejected by the mm register rule).
X86_SSE_VECTOR = {
    "addps", "addss", "andnps", "andps", "cmpps", "cmpss", "comiss", "cvtsi2ss", "cvtss2si",
    "cvttss2si", "divps", "divss", "ldmxcsr", "maxps", "maxss", "minps", "minss", "movaps",
    "movhlps", "movhps", "movlhps", "movlps", "movmskps", "movss", "movups", "mulps", "mulss",
    "orps", "rcpps", "rcpss", "rsqrtps", "rsqrtss", "shufps", "sqrtps", "sqrtss", "stmxcsr",
    "subps", "subss", "ucomiss", "unpckhps", "unpcklps", "xorps", "movntps",
}
X86_SSE2_VECTOR = {
    "addpd", "addsd", "andnpd", "andpd", "cmppd", "cmpsd", "comisd", "cvtdq2pd", "cvtdq2ps",
    "cvtpd2dq", "cvtpd2ps", "cvtps2dq", "cvtps2pd", "cvtsd2si", "cvtsd2ss", "cvtsi2sd",
    "cvtss2sd", "cvttpd2dq", "cvttps2dq", "cvttsd2si", "divpd", "divsd", "maxpd", "maxsd",
    "minpd", "minsd", "movapd", "movhpd", "movlpd", "movmskpd", "movsd", "movupd", "mulpd",
    "mulsd", "orpd", "shufpd", "sqrtpd", "sqrtsd", "subpd", "subsd", "ucomisd", "unpckhpd",
    "unpcklpd", "xorpd", "movd", "movq", "movdqa", "movdqu", "movntdq", "movntpd", "maskmovdqu",
    "packssdw", "packsswb", "packuswb", "paddb", "paddw", "paddd", "paddq", "paddsb", "paddsw",
    "paddusb", "paddusw", "pand", "pandn", "pavgb", "pavgw", "pcmpeqb", "pcmpeqw", "pcmpeqd",
    "pcmpgtb", "pcmpgtw", "pcmpgtd", "pextrw", "pinsrw", "pmaddwd", "pmaxsw", "pmaxub", "pminsw",
    "pminub", "pmovmskb", "pmulhuw", "pmulhw", "pmullw", "pmuludq", "por", "psadbw", "pshufd",
    "pshufhw", "pshuflw", "pslldq", "psllw", "pslld", "psllq", "psraw", "psrad", "psrldq", "psrlw",
    "psrld", "psrlq", "psubb", "psubw", "psubd", "psubq", "psubsb", "psubsw", "psubusb", "psubusw",
    "punpckhbw", "punpckhwd", "punpckhdq", "punpckhqdq", "punpcklbw", "punpcklwd", "punpckldq",
    "punpcklqdq", "pxor",
}

# LLVM prints CMPPS and its kin with predicate pseudo-mnemonics.
X86_SSE_PREDICATES = ["eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord"]
X86_SSE_COMPARES = {"cmp" + p + s for p in X86_SSE_PREDICATES for s in ("ps", "ss", "pd", "sd")}

X86_BASELINE = frozenset(X86_GENERAL | X86_X87 | X86_SSE_VECTOR | X86_SSE2_VECTOR | X86_SSE_COMPARES)

# ---- x86-64: the 256-bit tier (AVX, AVX2, FMA, BMI1, BMI2, F16C) -------------

X86_SSE3_VECTOR = {"addsubpd", "addsubps", "haddpd", "haddps", "hsubpd", "hsubps", "lddqu",
                   "movddup", "movshdup", "movsldup"}
X86_SSSE3_VECTOR = {"pabsb", "pabsw", "pabsd", "palignr", "phaddw", "phaddd", "phaddsw", "phsubw",
                    "phsubd", "phsubsw", "pmaddubsw", "pmulhrsw", "pshufb", "psignb", "psignw",
                    "psignd"}
X86_SSE41_VECTOR = {
    "blendpd", "blendps", "blendvpd", "blendvps", "dppd", "dpps", "extractps", "insertps",
    "movntdqa", "mpsadbw", "packusdw", "pblendvb", "pblendw", "pcmpeqq", "pextrb", "pextrd",
    "pextrq", "phminposuw", "pinsrb", "pinsrd", "pinsrq", "pmaxsb", "pmaxsd", "pmaxud", "pmaxuw",
    "pminsb", "pminsd", "pminud", "pminuw", "pmovsxbw", "pmovsxbd", "pmovsxbq", "pmovsxwd",
    "pmovsxwq", "pmovsxdq", "pmovzxbw", "pmovzxbd", "pmovzxbq", "pmovzxwd", "pmovzxwq",
    "pmovzxdq", "pmuldq", "pmulld", "ptest", "roundpd", "roundps", "roundsd", "roundss",
}
X86_SSE42_VECTOR = {"pcmpestri", "pcmpestrm", "pcmpistri", "pcmpistrm", "pcmpgtq"}

# AVX's VEX forms of the SSE..SSE4.2 vector instructions (a name with no VEX
# form never occurs, so listing it allows nothing), with AVX's 32 compare
# predicates.
X86_AVX_PREDICATES = [
    "eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord", "eq_uq", "nge", "ngt", "false", "neq_oq",
    "ge", "gt", "true", "eq_os", "lt_oq", "le_oq", "unord_s", "neq_us", "nlt_uq", "nle_uq", "ord_s",
    "eq_us", "nge_uq", "ngt_uq", "false_os", "neq_os", "ge_oq", "gt_oq", "true_us",
]
X86_AVX = {"v" + m for m in (X86_SSE_VECTOR | X86_SSE2_VECTOR | X86_SSE3_VECTOR | X86_SSSE3_VECTOR
                              | X86_SSE41_VECTOR | X86_SSE42_VECTOR)}
X86_AVX |= {"vcmp" + p + s for p in X86_AVX_PREDICATES for s in ("ps", "ss", "pd", "sd")}
X86_AVX |= {
    "vbroadcastss", "vbroadcastsd", "vbroadcastf128", "vextractf128", "vinsertf128", "vperm2f128",
    "vpermilpd", "vpermilps", "vmaskmovps", "vmaskmovpd", "vtestps", "vtestpd", "vzeroall",
    "vzeroupper", "vldmxcsr", "vstmxcsr",
}
X86_AVX2 = {
    "vbroadcasti128", "vextracti128", "vinserti128", "vperm2i128", "vpermd", "vpermps", "vpermq",
    "vpermpd", "vpbroadcastb", "vpbroadcastw", "vpbroadcastd", "vpbroadcastq", "vpmaskmovd",
    "vpmaskmovq", "vpsllvd", "vpsllvq", "vpsrlvd", "vpsrlvq", "vpsravd", "vgatherdps", "vgatherdpd",
    "vgatherqps", "vgatherqpd", "vpgatherdd", "vpgatherdq", "vpgatherqd", "vpgatherqq", "vpblendd",
}
X86_FMA = {"vf" + n + op + order + kind
           for n in ("", "n") for op in ("madd", "msub")
           for order in ("132", "213", "231") for kind in ("ps", "pd", "ss", "sd")}
X86_FMA |= {"vf" + op + order + kind
            for op in ("maddsub", "msubadd") for order in ("132", "213", "231") for kind in ("ps", "pd")}
X86_F16C = {"vcvtph2ps", "vcvtps2ph"}
X86_BMI1 = {"andn", "bextr", "blsi", "blsmsk", "blsr", "tzcnt"}
X86_BMI2 = {"bzhi", "mulx", "pdep", "pext", "rorx", "sarx", "shlx", "shrx"}

X86_TIER_256 = frozenset(X86_AVX | X86_AVX2 | X86_FMA | X86_F16C | X86_BMI1 | X86_BMI2)

# ---- x86-64: the exceptions ---------------------------------------------------

# Demangled qualified names (the text of llvm-objdump -C before the parameter
# list), each with the mnemonics it may use beyond the baseline and whether
# it may use ymm registers and VEX encoding. Nothing here allows EVEX, zmm,
# k registers, xmm16-31 or AVX-512 mnemonics.
X86_EXCEPTIONS = {
    # src/simd_avx2.cpp, target("avx2,fma,bmi,bmi2,f16c")
    "mir::core::simd::first_difference_256": (X86_TIER_256, True),
    "mir::core::simd::first_byte_256": (X86_TIER_256, True),
    "mir::core::simd::first_in_range_256": (X86_TIER_256, True),
    "mir::core::simd::mask_equal_256": (X86_TIER_256, True),
    "mir::core::simd::mask_in_range_256": (X86_TIER_256, True),
    # src/hash_avx2.cpp, target("avx2,fma,bmi,bmi2,f16c")
    "mir::core::blake3::hash_chunks_256": (X86_TIER_256, True),
    "mir::core::blake3::hash_parents_256": (X86_TIER_256, True),
    # src/simd_x86_64.S
    "mir_simd_cpuid": (frozenset({"cpuid"}), False),
    "mir_simd_xgetbv": (frozenset({"xgetbv"}), False),
}

X86_PREFIXES = frozenset({
    "lock", "rep", "repe", "repz", "repne", "repnz", "data16", "data32", "addr32", "cs", "ds", "es",
    "ss", "fs", "gs", "notrack", "bnd", "rex", "rex.w", "rex64", "xacquire", "xrelease",
    "{vex}", "{vex2}", "{vex3}", "{evex}", "{disp8}", "{disp32}", "{load}", "{store}",
})

X86_LEGACY_PREFIX_BYTES = frozenset({0x66, 0x67, 0xf0, 0xf2, 0xf3, 0x2e, 0x36, 0x3e, 0x26, 0x64, 0x65})

RE_X86_ZMM = re.compile(r"\bzmm\d+\b")
RE_X86_HIGH_VECTOR = re.compile(r"\b[xy]mm(1[6-9]|2[0-9]|3[01])\b")
RE_X86_YMM = re.compile(r"\bymm\d+\b")
RE_X86_MASK = re.compile(r"\bk[0-7]\b")
RE_X86_MMX = re.compile(r"\bmm[0-7]\b")
RE_HEX_BYTE = re.compile(r"^[0-9a-f]{2}$")


def x86_encoding(raw):
    """'vex', 'evex', 'xop' or None, from the first byte after the prefixes."""
    index = 0
    while index < len(raw) and (raw[index] in X86_LEGACY_PREFIX_BYTES or 0x40 <= raw[index] <= 0x4f):
        index += 1
    if index >= len(raw):
        return None
    first = raw[index]
    if first == 0x62:
        return "evex"  # BOUND does not exist in 64-bit mode
    if first in (0xc4, 0xc5):
        return "vex"   # LES and LDS do not exist in 64-bit mode
    if first == 0x8f and index + 1 < len(raw) and (raw[index + 1] >> 3) & 7 != 0:
        return "xop"   # POP r/m is 8f /0; XOP has map select >= 8 there
    return None


def x86_findings(function, mnemonic, operands, raw):
    extra, wide = X86_EXCEPTIONS.get(function, (frozenset(), False))
    reasons = []
    encoding = x86_encoding(raw)
    if encoding == "evex":
        reasons.append("EVEX encoding (AVX-512)")
    if encoding == "xop":
        reasons.append("XOP encoding")
    if encoding == "vex" and not wide:
        reasons.append("VEX encoding")
    if "{" in operands:
        reasons.append("EVEX operand decoration")
    if RE_X86_ZMM.search(operands):
        reasons.append("zmm register (AVX-512)")
    if RE_X86_HIGH_VECTOR.search(operands):
        reasons.append("vector register 16-31 (AVX-512)")
    if RE_X86_MASK.search(operands):
        reasons.append("mask register (AVX-512)")
    if RE_X86_MMX.search(operands):
        reasons.append("MMX register")
    if not wide and RE_X86_YMM.search(operands):
        reasons.append("ymm register (AVX)")
    if mnemonic not in X86_BASELINE and mnemonic not in extra and not x86_is_rep_bsf(mnemonic, raw):
        reasons.append("mnemonic outside the baseline")
    return reasons


def x86_is_rep_bsf(mnemonic, raw):
    """True for `tzcnt` encoded F3 [REX] 0F BC: the compiler's `rep bsf`, emitted for a
    trailing-zero count whose zero input is undefined. Every x86-64 processor executes it: as BSF
    where BMI1 is absent (REP is ignored), as TZCNT where present, and the two agree on every
    nonzero input. LZCNT (F3 0F BD) is not admitted: it differs from BSR on every input."""
    if mnemonic != "tzcnt":
        return False
    index = 0
    saw_rep = False
    while index < len(raw) and (raw[index] in X86_LEGACY_PREFIX_BYTES or 0x40 <= raw[index] <= 0x4f):
        if raw[index] == 0xf3:
            saw_rep = True
        index += 1
    return saw_rep and index + 1 < len(raw) and raw[index] == 0x0f and raw[index + 1] == 0xbc


# ---- AArch64: the deny-list ---------------------------------------------------

# Exact mnemonics of later extensions, with the extension named in reports.
A64_FORBIDDEN = {}


def forbid(extension, mnemonics):
    for mnemonic in mnemonics:
        A64_FORBIDDEN[mnemonic] = extension


forbid("AES", ["aese", "aesd", "aesmc", "aesimc"])
forbid("SHA3", ["eor3", "bcax", "rax1", "xar"])
forbid("dot product", ["sdot", "udot", "usdot", "sudot"])
forbid("I8MM", ["smmla", "ummla", "usmmla"])
forbid("BF16", ["bfcvt", "bfcvtn", "bfcvtn2", "bfdot", "bfmlalb", "bfmlalt", "bfmmla"])
forbid("RDM", ["sqrdmlah", "sqrdmlsh"])
forbid("FCMA", ["fcmla", "fcadd"])
forbid("JSCVT", ["fjcvtzs"])
forbid("FHM", ["fmlal", "fmlal2", "fmlsl", "fmlsl2"])
forbid("FRINTTS", ["frint32x", "frint32z", "frint64x", "frint64z"])
forbid("FlagM", ["cfinv", "rmif", "setf8", "setf16", "axflag", "xaflag"])
forbid("SB", ["sb"])
forbid("LOR", ["ldlar", "ldlarb", "ldlarh", "stllr", "stllrb", "stllrh"])
forbid("RCpc3", ["ldiapp", "stilp"])
forbid("MTE", ["irg", "gmi", "addg", "subg", "subp", "subps", "cmpp", "stg", "st2g", "stzg",
               "stz2g", "stgp", "ldg", "ldgm", "stgm", "stzgm"])
forbid("PAuth", ["pacia", "pacib", "pacda", "pacdb", "pacga", "paciza", "pacizb", "pacdza",
                 "pacdzb", "autia", "autib", "autda", "autdb", "autiza", "autizb", "autdza",
                 "autdzb", "xpaci", "xpacd", "braa", "brab", "braaz", "brabz", "blraa", "blrab",
                 "blraaz", "blrabz", "retaa", "retab", "eretaa", "eretab", "ldraa", "ldrab"])
forbid("LS64", ["ld64b", "st64b", "st64bv", "st64bv0"])
forbid("WFxT", ["wfet", "wfit"])
forbid("TME", ["tstart", "tcommit", "tcancel", "ttest"])
forbid("SME", ["smstart", "smstop", "zero"])
forbid("CSSC", ["ctz"])

# Mnemonic prefixes of later extensions: every mnemonic of the extension
# starts with one, and no Armv8.0-A mnemonic does.
A64_FORBIDDEN_PREFIXES = [
    ("CRC32", "crc32"),
    ("SHA1", "sha1"), ("SHA256", "sha256"), ("SHA512", "sha512"),
    ("SM3", "sm3"), ("SM4", "sm4"),
    ("RCpc", "ldapr"), ("RCpc2", "ldapur"), ("RCpc2", "stlur"),
    ("MOPS", "cpyf"), ("MOPS", "cpyp"), ("MOPS", "cpym"), ("MOPS", "cpye"),
    ("MOPS", "setp"), ("MOPS", "setm"), ("MOPS", "sete"), ("MOPS", "setgp"), ("MOPS", "setgm"),
    ("MOPS", "setge"),
    ("HBC", "bc."),
    ("GCS", "gcs"),
]

# LSE (and LSE128) atomics, allowed only inside the outline-atomics helpers.
A64_LSE_PREFIXES = [
    "cas", "swp", "ldadd", "ldclr", "ldeor", "ldset", "ldsmax", "ldsmin", "ldumax", "ldumin",
    "stadd", "stclr", "steor", "stset", "stsmax", "stsmin", "stumax", "stumin",
]

# The outline-atomics helpers of the runtime (compiler-rt and libgcc), by
# their one naming pattern: __aarch64_<operation><size>_<order>.
RE_A64_OUTLINE_ATOMICS = re.compile(
    r"^__aarch64_(cas|casp|swp|ldadd|ldclr|ldeor|ldset)(1|2|4|8|16)_(relax|acq|rel|acq_rel|sync)$")

# Floating-point mnemonics that take half precision in Armv8.0-A: the
# conversions. Any other f-mnemonic with a half-precision operand is FP16.
A64_FP16_IN_BASE = frozenset({"fcvt", "fcvtl", "fcvtl2", "fcvtn", "fcvtn2"})

# CSSC's general-register forms of mnemonics that Advanced SIMD also has.
A64_CSSC_SHARED = frozenset({"abs", "cnt", "smax", "smin", "umax", "umin"})

RE_A64_X18 = re.compile(r"\b[xw]18\b")
RE_A64_SVE = re.compile(r"\bz([0-9]|[12][0-9]|3[01])(\.[bhsdq])?\b|\bp([0-9]|1[0-5])(/[zm]|\.[bhsdq])?\b|\bffr\b|\bza(\d|\b|\[)")
RE_A64_HALF = re.compile(r"\bh([0-9]|[12][0-9]|3[01])\b|\.[48]h\b")
RE_A64_GENERAL_FIRST = re.compile(r"^\s*[wx]([0-9]|[12][0-9]|30|zr)\b")
RE_A64_LATER_SYSTEM = re.compile(r"\b(rndr|rndrrs|ssbs|dit|tco|cvap|cvadp|cgvac|cgdvac)\b")


def a64_findings(function, mnemonic, operands):
    reasons = []
    if RE_A64_X18.search(operands):
        reasons.append("register x18 (reserved)")
    if mnemonic in A64_FORBIDDEN:
        reasons.append(A64_FORBIDDEN[mnemonic] + " instruction")
    for extension, prefix in A64_FORBIDDEN_PREFIXES:
        if mnemonic.startswith(prefix):
            reasons.append(extension + " instruction")
            break
    if any(mnemonic.startswith(prefix) for prefix in A64_LSE_PREFIXES):
        if not RE_A64_OUTLINE_ATOMICS.match(function):
            reasons.append("LSE atomic")
    if RE_A64_SVE.search(operands):
        reasons.append("SVE or SME register")
    if mnemonic.startswith("f") and mnemonic not in A64_FP16_IN_BASE and RE_A64_HALF.search(operands):
        reasons.append("FP16 arithmetic")
    if mnemonic in A64_CSSC_SHARED and RE_A64_GENERAL_FIRST.match(operands):
        reasons.append("CSSC instruction")
    if mnemonic in ("mrs", "msr", "dc") and RE_A64_LATER_SYSTEM.search(operands):
        reasons.append("system register or operation of a later extension")
    return reasons


# ---- Disassembly --------------------------------------------------------------

RE_LABEL = re.compile(r"^[0-9a-fA-F]+ <(.*)>:\s*$")
RE_INSTRUCTION = re.compile(r"^\s*([0-9a-fA-F]+):\s(.*)$")
RE_ANNOTATION = re.compile(r"<[^>]*>")


class ToolError(Exception):
    pass


def qualified_name(label):
    """The demangled name before its parameter list, without a return type
    or calling convention ahead of it (the Microsoft demangling prints both;
    a template name keeps its whole text, which no exception lists)."""
    cut = label.find("(")
    name = label
    if cut > 0:
        name = label[:cut]
    if "<" not in name:
        name = name.split(" ")[-1]
    return name


def exception_name(name, table):
    """`name`, or without one leading underscore (Mach-O C names), if listed."""
    if name in table:
        return name
    if name.startswith("_") and name[1:] in table:
        return name[1:]
    return name


def disassemble(objdump, arch, path):
    command = [objdump, "-d", "-C"]
    if arch == "x86_64":
        command.append("--x86-asm-syntax=intel")
    else:
        command.append("--no-show-raw-insn")
    command.append(path)
    try:
        completed = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   universal_newlines=True, check=False)
    except OSError as error:
        raise ToolError("cannot run %s: %s" % (objdump, error))
    if completed.returncode != 0:
        raise ToolError("%s failed on %s: %s" % (objdump, path, completed.stderr.strip()))
    return completed.stdout


def check_object(objdump, arch, path):
    """Every finding of one object as (object, function, address, text, reason)."""
    findings = []
    function = "<no symbol>"
    for line in disassemble(objdump, arch, path).splitlines():
        label = RE_LABEL.match(line)
        if label:
            name = qualified_name(label.group(1))
            if arch == "x86_64":
                function = exception_name(name, X86_EXCEPTIONS)
            else:
                function = name
            continue
        instruction = RE_INSTRUCTION.match(line)
        if not instruction:
            continue
        address = int(instruction.group(1), 16)
        text = instruction.group(2)
        if arch == "x86_64":
            text = text.split("#", 1)[0]
        else:
            text = text.split("//", 1)[0]
        text = RE_ANNOTATION.sub("", text)
        tokens = text.split()
        raw = []
        index = 0
        if arch == "x86_64":
            while index < len(tokens) and RE_HEX_BYTE.match(tokens[index]):
                raw.append(int(tokens[index], 16))
                index += 1
            while index < len(tokens) and tokens[index].lower() in X86_PREFIXES:
                index += 1
        if index >= len(tokens):
            continue  # a continuation line of raw bytes, or nothing
        mnemonic = tokens[index].lower()
        operands = " ".join(tokens[index + 1:]).lower()
        if mnemonic.startswith("."):
            continue  # data in a code section (.word, .byte)
        shown = (mnemonic + " " + operands).strip()
        if mnemonic in ("<unknown>", "(bad)", "unknown"):
            findings.append((path, function, address, shown, "undecodable bytes"))
            continue
        if arch == "x86_64":
            reasons = x86_findings(function, mnemonic, operands, raw)
        else:
            reasons = a64_findings(function, mnemonic, operands)
        for reason in reasons:
            findings.append((path, function, address, shown, reason))
    return findings


def report(findings, out):
    for path, function, address, shown, reason in sorted(set(findings)):
        out.write("%s: %s: 0x%x: %s: %s\n" % (path, function, address, shown, reason))


# ---- Self-test over check_baseline_cases/ ---------------------------------------

def case_header(path):
    """(expect, arch, flags) from a case's first three lines:
    // expect: clean|flagged
    // arch: x86_64|aarch64
    // flags: <compiler flags>"""
    with open(path) as source:
        lines = [source.readline().strip() for _ in range(3)]
    fields = {}
    for line in lines:
        if not line.startswith("//") or ":" not in line:
            raise ToolError("%s: the first three lines must be // expect:, // arch:, // flags:" % path)
        key, value = line[2:].split(":", 1)
        fields[key.strip()] = value.strip()
    expect = fields.get("expect")
    arch = fields.get("arch")
    if expect not in ("clean", "flagged") or arch not in ("x86_64", "aarch64") or "flags" not in fields:
        raise ToolError("%s: bad case header" % path)
    return expect, arch, fields["flags"].split()


def self_test(objdump, compiler, directory, out):
    names = sorted(name for name in os.listdir(directory) if name.endswith(".c"))
    if not names:
        raise ToolError("no cases in %s" % directory)
    failed = 0
    with tempfile.TemporaryDirectory() as scratch:
        for name in names:
            source = os.path.join(directory, name)
            expect, arch, flags = case_header(source)
            obj = os.path.join(scratch, name + ".o")
            command = [compiler, "--target=%s-unknown-linux-gnu" % arch, "-c", "-O2", "-nostdinc"]
            command += flags + [source, "-o", obj]
            compiled = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                      universal_newlines=True, check=False)
            if compiled.returncode != 0:
                raise ToolError("cannot compile %s: %s" % (name, compiled.stderr.strip()))
            findings = check_object(objdump, arch, obj)
            outcome = "flagged" if findings else "clean"
            if outcome == expect:
                out.write("ok %s (%s)\n" % (name, outcome))
            else:
                failed += 1
                out.write("FAIL %s: expected %s, found %s\n" % (name, expect, outcome))
                report(findings, out)
    out.write("%d cases, %d failed\n" % (len(names), failed))
    return 1 if failed else 0


def main(argv):
    parser = argparse.ArgumentParser(description="Report instructions outside the MIR baseline.")
    parser.add_argument("--arch", choices=["x86_64", "aarch64"])
    parser.add_argument("--objdump", required=True, help="path to llvm-objdump")
    parser.add_argument("--self-test", metavar="DIRECTORY", help="compile and check the cases in DIRECTORY")
    parser.add_argument("--cc", help="the compiler for --self-test (the seed's clang)")
    parser.add_argument("objects", nargs="*")
    arguments = parser.parse_args(argv)
    try:
        if arguments.self_test:
            if not arguments.cc or arguments.objects:
                parser.error("--self-test takes --cc and no objects")
            return self_test(arguments.objdump, arguments.cc, arguments.self_test, sys.stdout)
        if not arguments.arch or not arguments.objects:
            parser.error("give --arch and at least one object")
        findings = []
        for path in arguments.objects:
            findings += check_object(arguments.objdump, arguments.arch, path)
        report(findings, sys.stdout)
        return 1 if findings else 0
    except ToolError as error:
        sys.stderr.write("check_baseline: %s\n" % error)
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
