/* float_oracle: the hardware reference for MIR.Core's software IEEE 754
 * arithmetic (number.hpp). A test oracle outside the MIR dialect: C, built
 * natively by the vendor's compiler against the vendor's C headers, for
 * x86-64 and for AArch64 (run under emulation where no AArch64 host exists).
 * Every operation is one hardware instruction issued by inline assembly,
 * with the rounding mode written to the control register and the five
 * exception flags read back from the status register, so no compiler
 * transformation, library routine or fenv emulation stands between a record
 * and the hardware. Build:
 *
 *     cc -O1 -o float_oracle mir/core/tools/float_oracle.c
 *
 * Two modes. `float_oracle generate <count>` writes the input stream for the
 * architecture it was built for: <count> records for every (operation,
 * format, rounding mode, auxiliary) the hardware covers, operands drawn by a
 * fixed-seed generator weighted toward the special cases. `float_oracle`
 * with no argument reads records from stdin and writes each with its result.
 * The integrator commits the output of
 *
 *     float_oracle generate 400 | float_oracle > mir/core/tests/data/float_oracle_<arch>.txt
 *
 * with <arch> x86_64 or aarch64.
 *
 * Record: one line of space-separated tokens, lowercase hexadecimal without
 * prefix for bit patterns, '-' for an absent field, '#' starting a comment:
 *
 *     op format mode a b c aux [result flags]
 *
 *   op      add sub mul div fma sqrt rem cvt rint rintx cmpq cmps toint fromint
 *           minx86 maxx86 (x86 MINSS/MINSD, MAXSS/MAXSD, a the destination),
 *           minnum maxnum (AArch64 FMINNM, FMAXNM), minimum maximum (FMIN, FMAX)
 *   format  h s d x (binary16, binary32, binary64, x87 extended): the
 *           operands' format; for fromint the result's
 *   mode    ne tz up dn na (nearest even, toward zero, upward, downward,
 *           nearest away)
 *   a b c   operands (fromint: a is the integer's bits)
 *   aux     cvt: the result's format letter; toint, fromint: s16 s32 s64 u32
 *           u64; otherwise '-'
 *   result  the result's bits; cmpq and cmps: lt eq gt un
 *   flags   two hex digits: invalid 1, divide by zero 2, overflow 4,
 *           underflow 8, inexact 10 (number.hpp's float_* bits)
 *
 * fma is a * b + c: x86 VFMADD213 with a in the destination register,
 * AArch64 FMADD with c as the addend. rem is IEEE remainder: x87 FPREM1 on
 * x86-64 (operands loaded into the x87 unit exactly), not available on
 * AArch64. rint does not raise inexact, rintx does. In the main stream
 * binary16 is covered by conversions only (F16C on x86-64; the Armv8.0
 * baseline has FCVT only); `generate-fp16` adds its arithmetic for FEAT_FP16
 * under emulation (see generate_fp16).
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned __int128 u128;

enum mode { mode_ne, mode_tz, mode_up, mode_dn, mode_na };
static const char *const mode_names[5] = {"ne", "tz", "up", "dn", "na"};

/* ---- Formats -------------------------------------------------------------- */

struct format {
    char letter;
    int precision;
    int width;
    int exponent_shift;
    unsigned exponent_all_ones;
    int bias;
    int explicit_integer;
};

static const struct format formats[4] = {
    {'h', 11, 16, 10, 0x1F, 15, 0},
    {'s', 24, 32, 23, 0xFF, 127, 0},
    {'d', 53, 64, 52, 0x7FF, 1023, 0},
    {'x', 64, 80, 64, 0x7FFF, 16383, 1},
};

static const struct format *format_of(char letter) {
    for (int i = 0; i < 4; i++) {
        if (formats[i].letter == letter) {
            return &formats[i];
        }
    }
    fprintf(stderr, "float_oracle: unknown format %c\n", letter);
    exit(2);
}

static u128 compose(const struct format *f, int negative, unsigned biased, u128 fraction) {
    u128 bits = ((u128)(negative ? 1 : 0) << (f->width - 1)) | ((u128)biased << f->exponent_shift);
    u128 fraction_mask = ((u128)1 << (f->precision - 1)) - 1;
    bits |= fraction & fraction_mask;
    if (f->explicit_integer && biased != 0) {
        bits |= (u128)1 << 63;
    }
    return bits;
}

/* ---- Hexadecimal text ------------------------------------------------------ */

static void print_hex(u128 value, int digits) {
    char text[40];
    for (int i = digits - 1; i >= 0; i--) {
        text[i] = "0123456789abcdef"[(unsigned)(value & 15)];
        value >>= 4;
    }
    text[digits] = 0;
    fputs(text, stdout);
}

static int format_digits(char letter) {
    switch (letter) {
    case 'h': return 4;
    case 's': return 8;
    case 'd': return 16;
    case 'x': return 20;
    default: return 32;
    }
}

static int integer_width(const char *aux) {
    return atoi(aux + 1);
}

static u128 parse_hex(const char *text) {
    u128 value = 0;
    for (const char *c = text; *c; c++) {
        int digit = -1;
        if (*c >= '0' && *c <= '9') digit = *c - '0';
        if (*c >= 'a' && *c <= 'f') digit = *c - 'a' + 10;
        if (*c >= 'A' && *c <= 'F') digit = *c - 'A' + 10;
        if (digit < 0) {
            fprintf(stderr, "float_oracle: bad hex %s\n", text);
            exit(2);
        }
        value = (value << 4) | (u128)digit;
    }
    return value;
}

/* ---- Generator ------------------------------------------------------------- */

static uint64_t rng_state = 0x9E3779B97F4A7C15ull;

static uint64_t next(void) {
    /* xorshift64* */
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 0x2545F4914F6CDD1Dull;
}

static u128 random_fraction(const struct format *f) {
    u128 value = ((u128)next() << 64) | next();
    return value & (((u128)1 << (f->precision - 1)) - 1);
}

/* An operand weighted toward the special cases: signed zeros, the smallest
 * and largest subnormals, the smallest normal, the largest finite value,
 * infinities, quiet and signaling NaNs with payloads, one and its
 * neighbours, values near the ends of the exponent range, all-ones
 * significands (one unit below a power of two), and random values; for x87
 * also its invalid encodings and pseudo-denormals. */
static u128 special_operand(const struct format *f) {
    int negative = (int)(next() & 1);
    unsigned top = f->exponent_all_ones;
    u128 all = ((u128)1 << (f->precision - 1)) - 1;
    u128 quiet = (u128)1 << (f->precision - 2);
    unsigned kinds = f->explicit_integer ? 18 : 16;
    switch ((unsigned)(next() % kinds)) {
    case 0: return compose(f, negative, 0, 0);
    case 1: return compose(f, negative, 0, 1);
    case 2: return compose(f, negative, 0, all);
    case 3: return compose(f, negative, 1, 0);
    case 4: return compose(f, negative, top - 1, all);
    case 5: return compose(f, negative, top, 0);
    case 6: return compose(f, negative, top, quiet | (random_fraction(f) & (quiet - 1)));
    case 7: {
        u128 payload = random_fraction(f) & (quiet - 1);
        if (payload == 0) payload = 1;
        return compose(f, negative, top, payload);
    }
    case 8: return compose(f, negative, (unsigned)f->bias, 0);
    case 9: return compose(f, negative, (unsigned)f->bias - (unsigned)(next() & 1), (next() & 1) ? 1 : all);
    case 10: return compose(f, negative, 0, random_fraction(f));
    case 11: return compose(f, negative, 1 + (unsigned)(next() % (top - 1)), random_fraction(f));
    case 12: return compose(f, negative, 1 + (unsigned)(next() % 3), random_fraction(f));
    case 13: return compose(f, negative, top - 1 - (unsigned)(next() % 3), random_fraction(f));
    case 14: return compose(f, negative, 1 + (unsigned)(next() % (top - 1)), all);
    case 15: return compose(f, negative, (unsigned)f->bias - 4 + (unsigned)(next() % 9), random_fraction(f));
    case 16: {
        /* x87 invalid encodings: unnormal, pseudo-infinity, pseudo-NaN. */
        u128 sign = (u128)negative << 79;
        unsigned which = (unsigned)(next() % 3);
        if (which == 0) return sign | ((u128)(1 + (unsigned)(next() % (top - 1))) << 64) | (random_fraction(f) & all);
        if (which == 1) return sign | ((u128)top << 64);
        return sign | ((u128)top << 64) | (random_fraction(f) & all) | 1;
    }
    default:
        /* x87 pseudo-denormal: biased exponent 0, integer bit set. */
        return ((u128)negative << 79) | ((u128)1 << 63) | (random_fraction(f) & all);
    }
}

static unsigned biased_of(const struct format *f, u128 bits) {
    return (unsigned)(bits >> f->exponent_shift) & f->exponent_all_ones;
}

/* A second operand: independent, or of a's exponent less 0, 1, p - 1, p,
 * p + 1 or p + 2 with a random significand and either sign, which places
 * its leading bit at, next to, or just past a's rounding position. */
static u128 second_operand(const struct format *f, u128 a) {
    if (next() & 1) {
        return special_operand(f);
    }
    int offsets[6] = {0, 1, f->precision - 1, f->precision, f->precision + 1, f->precision + 2};
    int biased = (int)biased_of(f, a) - offsets[next() % 6];
    if (biased >= (int)f->exponent_all_ones || biased_of(f, a) == f->exponent_all_ones) {
        return special_operand(f);
    }
    int negative = (int)(next() & 1);
    if (biased < 1) {
        return compose(f, negative, 0, random_fraction(f));
    }
    return compose(f, negative, (unsigned)biased, random_fraction(f));
}

/* An addend for fma near the product's exponent, or independent. */
static u128 third_operand(const struct format *f, u128 a, u128 b) {
    if (next() % 3 == 0) {
        return special_operand(f);
    }
    int biased = (int)biased_of(f, a) + (int)biased_of(f, b) - f->bias + (int)(next() % 5) - 2;
    if (biased >= (int)f->exponent_all_ones || biased < 1) {
        return special_operand(f);
    }
    return compose(f, (int)(next() & 1), (unsigned)biased, random_fraction(f));
}

static uint64_t special_integer(int width, int is_signed, int precision) {
    uint64_t mask = width == 64 ? ~0ull : ((1ull << width) - 1);
    uint64_t minimum = is_signed ? (1ull << (width - 1)) : 0;
    uint64_t maximum = is_signed ? (mask >> 1) : mask;
    uint64_t p = precision < 64 ? (1ull << precision) : 0;
    switch ((unsigned)(next() % 12)) {
    case 0: return 0;
    case 1: return 1;
    case 2: return mask; /* -1 when signed */
    case 3: return minimum;
    case 4: return maximum;
    case 5: return (maximum - 1) & mask;
    case 6: return (minimum + 1) & mask;
    case 7: return (p - 1) & mask;
    case 8: return (p + 1) & mask;
    case 9: return ((p << 1) + 1) & mask;
    case 10: return (next() >> (next() % 64)) & mask;
    default: return next() & mask;
    }
}

/* ---- Generation ------------------------------------------------------------ */

static void emit(const char *op, char format, int mode, const struct format *f, int operands, const char *aux) {
    u128 a = special_operand(f);
    u128 b = operands >= 2 ? second_operand(f, a) : 0;
    u128 c = operands >= 3 ? third_operand(f, a, b) : 0;
    int digits = format_digits(format);
    printf("%s %c %s ", op, format, mode_names[mode]);
    print_hex(a, digits);
    fputc(' ', stdout);
    if (operands >= 2) print_hex(b, digits); else fputc('-', stdout);
    fputc(' ', stdout);
    if (operands >= 3) print_hex(c, digits); else fputc('-', stdout);
    printf(" %s\n", aux);
}

static void emit_fromint(char format, int mode, const char *aux) {
    const struct format *f = format_of(format);
    int width = integer_width(aux);
    uint64_t value = special_integer(width, aux[0] == 's', f->precision);
    printf("fromint %c %s ", format, mode_names[mode]);
    print_hex(value, width / 4);
    printf(" - - %s\n", aux);
}

static void generate(int count) {
#if defined(__x86_64__)
    static const char sse_formats[2] = {'s', 'd'};
    for (int m = mode_ne; m <= mode_dn; m++) {
        for (int i = 0; i < 2; i++) {
            char fl = sse_formats[i];
            const struct format *f = format_of(fl);
            for (int n = 0; n < count; n++) emit("add", fl, m, f, 2, "-");
            for (int n = 0; n < count; n++) emit("sub", fl, m, f, 2, "-");
            for (int n = 0; n < count; n++) emit("mul", fl, m, f, 2, "-");
            for (int n = 0; n < count; n++) emit("div", fl, m, f, 2, "-");
            for (int n = 0; n < count; n++) emit("fma", fl, m, f, 3, "-");
            for (int n = 0; n < count; n++) emit("sqrt", fl, m, f, 1, "-");
            for (int n = 0; n < count; n++) emit("rint", fl, m, f, 1, "-");
            for (int n = 0; n < count; n++) emit("rintx", fl, m, f, 1, "-");
            for (int n = 0; n < count; n++) emit("toint", fl, m, f, 1, "s32");
            for (int n = 0; n < count; n++) emit("toint", fl, m, f, 1, "s64");
            for (int n = 0; n < count; n++) emit_fromint(fl, m, "s32");
            for (int n = 0; n < count; n++) emit_fromint(fl, m, "s64");
            for (int n = 0; n < count; n++) emit("cvt", fl, m, f, 1, fl == 's' ? "d" : "s");
            for (int n = 0; n < count; n++) emit("cvt", fl, m, f, 1, "x");
        }
        const struct format *x = format_of('x');
        for (int n = 0; n < count; n++) emit("add", 'x', m, x, 2, "-");
        for (int n = 0; n < count; n++) emit("sub", 'x', m, x, 2, "-");
        for (int n = 0; n < count; n++) emit("mul", 'x', m, x, 2, "-");
        for (int n = 0; n < count; n++) emit("div", 'x', m, x, 2, "-");
        for (int n = 0; n < count; n++) emit("sqrt", 'x', m, x, 1, "-");
        for (int n = 0; n < count; n++) emit("rintx", 'x', m, x, 1, "-");
        for (int n = 0; n < count; n++) emit("cvt", 'x', m, x, 1, "s");
        for (int n = 0; n < count; n++) emit("cvt", 'x', m, x, 1, "d");
        for (int n = 0; n < count; n++) emit("toint", 'x', m, x, 1, "s16");
        for (int n = 0; n < count; n++) emit("toint", 'x', m, x, 1, "s32");
        for (int n = 0; n < count; n++) emit("toint", 'x', m, x, 1, "s64");
        for (int n = 0; n < count; n++) emit("cvt", 's', m, format_of('s'), 1, "h");
    }
    /* Exact operations: one mode suffices. */
    for (int i = 0; i < 3; i++) {
        char fl = "sdx"[i];
        const struct format *f = format_of(fl);
        for (int n = 0; n < count; n++) emit("rem", fl, mode_ne, f, 2, "-");
        for (int n = 0; n < count; n++) emit("cmpq", fl, mode_ne, f, 2, "-");
        for (int n = 0; n < count; n++) emit("cmps", fl, mode_ne, f, 2, "-");
        if (fl != 'x') {
            for (int n = 0; n < count; n++) emit("minx86", fl, mode_ne, f, 2, "-");
            for (int n = 0; n < count; n++) emit("maxx86", fl, mode_ne, f, 2, "-");
        }
    }
    for (int n = 0; n < count; n++) emit("cvt", 'h', mode_ne, format_of('h'), 1, "s");
    for (int n = 0; n < count; n++) emit_fromint('x', mode_ne, "s16");
    for (int n = 0; n < count; n++) emit_fromint('x', mode_ne, "s32");
    for (int n = 0; n < count; n++) emit_fromint('x', mode_ne, "s64");
#elif defined(__aarch64__)
    static const char fp_formats[2] = {'s', 'd'};
    static const char *const integers[4] = {"s32", "s64", "u32", "u64"};
    for (int m = mode_ne; m <= mode_na; m++) {
        for (int i = 0; i < 2; i++) {
            char fl = fp_formats[i];
            const struct format *f = format_of(fl);
            if (m != mode_na) {
                for (int n = 0; n < count; n++) emit("add", fl, m, f, 2, "-");
                for (int n = 0; n < count; n++) emit("sub", fl, m, f, 2, "-");
                for (int n = 0; n < count; n++) emit("mul", fl, m, f, 2, "-");
                for (int n = 0; n < count; n++) emit("div", fl, m, f, 2, "-");
                for (int n = 0; n < count; n++) emit("fma", fl, m, f, 3, "-");
                for (int n = 0; n < count; n++) emit("sqrt", fl, m, f, 1, "-");
                for (int n = 0; n < count; n++) emit("rintx", fl, m, f, 1, "-");
                for (int n = 0; n < count; n++) emit("cvt", fl, m, f, 1, fl == 's' ? "d" : "s");
                for (int n = 0; n < count; n++) emit("cvt", fl, m, f, 1, "h");
                for (int k = 0; k < 4; k++) {
                    for (int n = 0; n < count; n++) emit_fromint(fl, m, integers[k]);
                }
            }
            for (int n = 0; n < count; n++) emit("rint", fl, m, f, 1, "-");
            for (int k = 0; k < 4; k++) {
                for (int n = 0; n < count; n++) emit("toint", fl, m, f, 1, integers[k]);
            }
        }
    }
    for (int i = 0; i < 2; i++) {
        char fl = fp_formats[i];
        const struct format *f = format_of(fl);
        for (int n = 0; n < count; n++) emit("cmpq", fl, mode_ne, f, 2, "-");
        for (int n = 0; n < count; n++) emit("cmps", fl, mode_ne, f, 2, "-");
        for (int n = 0; n < count; n++) emit("minnum", fl, mode_ne, f, 2, "-");
        for (int n = 0; n < count; n++) emit("maxnum", fl, mode_ne, f, 2, "-");
        for (int n = 0; n < count; n++) emit("minimum", fl, mode_ne, f, 2, "-");
        for (int n = 0; n < count; n++) emit("maximum", fl, mode_ne, f, 2, "-");
    }
    for (int n = 0; n < count; n++) emit("cvt", 'h', mode_ne, format_of('h'), 1, "s");
    for (int n = 0; n < count; n++) emit("cvt", 'h', mode_ne, format_of('h'), 1, "d");
#else
#error "float_oracle supports x86-64 and AArch64"
#endif
}

/* binary16 arithmetic, for AArch64 with FEAT_FP16 (Armv8.2): beyond the
 * Armv8.0 baseline, so it runs under `qemu-aarch64 -cpu max`, an emulated
 * witness. The integrator commits the output of
 *
 *     float_oracle generate-fp16 400 | qemu-aarch64 -cpu max float_oracle
 *
 * as mir/core/tests/data/float_oracle_aarch64_fp16.txt. */
static void generate_fp16(int count) {
#if defined(__aarch64__)
    static const char *const integers[4] = {"s32", "s64", "u32", "u64"};
    const struct format *h = format_of('h');
    for (int m = mode_ne; m <= mode_na; m++) {
        if (m != mode_na) {
            for (int n = 0; n < count; n++) emit("add", 'h', m, h, 2, "-");
            for (int n = 0; n < count; n++) emit("sub", 'h', m, h, 2, "-");
            for (int n = 0; n < count; n++) emit("mul", 'h', m, h, 2, "-");
            for (int n = 0; n < count; n++) emit("div", 'h', m, h, 2, "-");
            for (int n = 0; n < count; n++) emit("fma", 'h', m, h, 3, "-");
            for (int n = 0; n < count; n++) emit("sqrt", 'h', m, h, 1, "-");
            for (int n = 0; n < count; n++) emit("rintx", 'h', m, h, 1, "-");
            for (int k = 0; k < 4; k++) {
                for (int n = 0; n < count; n++) emit_fromint('h', m, integers[k]);
            }
        }
        for (int n = 0; n < count; n++) emit("rint", 'h', m, h, 1, "-");
        for (int k = 0; k < 4; k++) {
            for (int n = 0; n < count; n++) emit("toint", 'h', m, h, 1, integers[k]);
        }
    }
    for (int n = 0; n < count; n++) emit("cmpq", 'h', mode_ne, h, 2, "-");
    for (int n = 0; n < count; n++) emit("cmps", 'h', mode_ne, h, 2, "-");
    for (int n = 0; n < count; n++) emit("minnum", 'h', mode_ne, h, 2, "-");
    for (int n = 0; n < count; n++) emit("maxnum", 'h', mode_ne, h, 2, "-");
    for (int n = 0; n < count; n++) emit("minimum", 'h', mode_ne, h, 2, "-");
    for (int n = 0; n < count; n++) emit("maximum", 'h', mode_ne, h, 2, "-");
#else
    (void)count;
    fprintf(stderr, "float_oracle: binary16 arithmetic needs AArch64 with FEAT_FP16\n");
    exit(2);
#endif
}

/* ---- Hardware ---------------------------------------------------------------- */

struct outcome {
    u128 bits;
    const char *order; /* comparisons */
    unsigned flags;
};

#if defined(__x86_64__)

/* MXCSR: rounding control bits 13-14 (00 nearest, 01 down, 10 up, 11 toward
 * zero), all exceptions masked (bits 7-12), flags bits 0-5 (IE, DE, ZE, OE,
 * UE, PE). x87 control word: rounding control bits 10-11 (same encoding),
 * precision control bits 8-9 = 11 (64-bit significand), all masked. */
static unsigned rounding_control(int mode) {
    switch (mode) {
    case mode_ne: return 0;
    case mode_dn: return 1;
    case mode_up: return 2;
    case mode_tz: return 3;
    default:
        fprintf(stderr, "float_oracle: rounding mode not provided by x86\n");
        exit(2);
    }
}

static void set_mode(int mode) {
    uint32_t mxcsr = 0x1F80u | (rounding_control(mode) << 13);
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));
    uint16_t control = (uint16_t)(0x037Fu | (rounding_control(mode) << 10));
    __asm__ volatile("fninit\n\tfldcw %0" : : "m"(control));
}

/* IE, ZE, OE, UE, PE at bits 0, 2, 3, 4, 5 of MXCSR and of the x87 status
 * word, mapped to number.hpp's bits. */
static unsigned map_x86_flags(unsigned status) {
    unsigned flags = 0;
    if (status & 0x01) flags |= 1;
    if (status & 0x04) flags |= 2;
    if (status & 0x08) flags |= 4;
    if (status & 0x10) flags |= 8;
    if (status & 0x20) flags |= 16;
    return flags;
}

static unsigned sse_flags(void) {
    uint32_t mxcsr = 0;
    __asm__ volatile("stmxcsr %0" : "=m"(mxcsr));
    return map_x86_flags(mxcsr);
}

static void sse_clear(void) {
    uint32_t mxcsr = 0;
    __asm__ volatile("stmxcsr %0" : "=m"(mxcsr));
    mxcsr &= ~0x3Fu;
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));
}

static unsigned x87_flags(void) {
    uint16_t status = 0;
    __asm__ volatile("fnstsw %0" : "=m"(status));
    return map_x86_flags(status);
}

static void x87_clear(void) {
    __asm__ volatile("fnclex");
}

/* Memory images of x87 operands: 10 bytes, little-endian, in 16. */
struct x87_image { unsigned char bytes[16]; };

static struct x87_image to_image(u128 bits) {
    struct x87_image image;
    memset(&image, 0, sizeof image);
    for (int i = 0; i < 10; i++) image.bytes[i] = (unsigned char)(bits >> (8 * i));
    return image;
}

static u128 from_image(const struct x87_image *image) {
    u128 bits = 0;
    for (int i = 9; i >= 0; i--) bits = (bits << 8) | image->bytes[i];
    return bits;
}

#define SSE_BINARY(name, insn, mov, type)                                                   \
    static type name(type a, type b) {                                                     \
        type r;                                                                            \
        __asm__ volatile(mov " %1, %%xmm0\n\t" mov " %2, %%xmm1\n\t" insn " %%xmm1, %%xmm0\n\t" \
                         mov " %%xmm0, %0"                                                 \
                         : "=r"(r) : "r"(a), "r"(b) : "xmm0", "xmm1");                    \
        return r;                                                                          \
    }

SSE_BINARY(s_add, "addss", "movd", uint32_t)
SSE_BINARY(s_sub, "subss", "movd", uint32_t)
SSE_BINARY(s_mul, "mulss", "movd", uint32_t)
SSE_BINARY(s_div, "divss", "movd", uint32_t)
SSE_BINARY(d_add, "addsd", "movq", uint64_t)
SSE_BINARY(d_sub, "subsd", "movq", uint64_t)
SSE_BINARY(d_mul, "mulsd", "movq", uint64_t)
SSE_BINARY(d_div, "divsd", "movq", uint64_t)

/* xmm0 = xmm1 * xmm0 + xmm2 with xmm0 = a, xmm1 = b, xmm2 = c (Intel:
 * VFMADD213 xmm0, xmm1, xmm2). The assembler needs no -m flag for it. */
__attribute__((target("fma"))) static uint32_t s_fma(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t r;
    __asm__ volatile("movd %1, %%xmm0\n\tmovd %2, %%xmm1\n\tmovd %3, %%xmm2\n\t"
                     "vfmadd213ss %%xmm2, %%xmm1, %%xmm0\n\tmovd %%xmm0, %0"
                     : "=r"(r) : "r"(a), "r"(b), "r"(c) : "xmm0", "xmm1", "xmm2");
    return r;
}

__attribute__((target("fma"))) static uint64_t d_fma(uint64_t a, uint64_t b, uint64_t c) {
    uint64_t r;
    __asm__ volatile("movq %1, %%xmm0\n\tmovq %2, %%xmm1\n\tmovq %3, %%xmm2\n\t"
                     "vfmadd213sd %%xmm2, %%xmm1, %%xmm0\n\tmovq %%xmm0, %0"
                     : "=r"(r) : "r"(a), "r"(b), "r"(c) : "xmm0", "xmm1", "xmm2");
    return r;
}

static uint32_t s_sqrt(uint32_t a) {
    uint32_t r;
    __asm__ volatile("movd %1, %%xmm0\n\tsqrtss %%xmm0, %%xmm0\n\tmovd %%xmm0, %0" : "=r"(r) : "r"(a) : "xmm0");
    return r;
}

static uint64_t d_sqrt(uint64_t a) {
    uint64_t r;
    __asm__ volatile("movq %1, %%xmm0\n\tsqrtsd %%xmm0, %%xmm0\n\tmovq %%xmm0, %0" : "=r"(r) : "r"(a) : "xmm0");
    return r;
}

static uint64_t s_to_d(uint32_t a) {
    uint64_t r;
    __asm__ volatile("movd %1, %%xmm0\n\tcvtss2sd %%xmm0, %%xmm0\n\tmovq %%xmm0, %0" : "=r"(r) : "r"(a) : "xmm0");
    return r;
}

static uint32_t d_to_s(uint64_t a) {
    uint32_t r;
    __asm__ volatile("movq %1, %%xmm0\n\tcvtsd2ss %%xmm0, %%xmm0\n\tmovd %%xmm0, %0" : "=r"(r) : "r"(a) : "xmm0");
    return r;
}

/* ROUNDSS/ROUNDSD (SSE4.1): immediate bits 0-1 the mode as in MXCSR, bit 3
 * suppresses the precision exception. */
#define SSE_ROUND(name, insn, mov, type, imm)                                                 \
    __attribute__((target("sse4.1"))) static type name(type a) {                             \
        type r;                                                                              \
        __asm__ volatile(mov " %1, %%xmm0\n\t" insn " $" #imm ", %%xmm0, %%xmm0\n\t" mov " %%xmm0, %0" \
                         : "=r"(r) : "r"(a) : "xmm0");                                      \
        return r;                                                                            \
    }

SSE_ROUND(s_round_0, "roundss", "movd", uint32_t, 0)
SSE_ROUND(s_round_1, "roundss", "movd", uint32_t, 1)
SSE_ROUND(s_round_2, "roundss", "movd", uint32_t, 2)
SSE_ROUND(s_round_3, "roundss", "movd", uint32_t, 3)
SSE_ROUND(s_round_8, "roundss", "movd", uint32_t, 8)
SSE_ROUND(s_round_9, "roundss", "movd", uint32_t, 9)
SSE_ROUND(s_round_10, "roundss", "movd", uint32_t, 10)
SSE_ROUND(s_round_11, "roundss", "movd", uint32_t, 11)
SSE_ROUND(d_round_0, "roundsd", "movq", uint64_t, 0)
SSE_ROUND(d_round_1, "roundsd", "movq", uint64_t, 1)
SSE_ROUND(d_round_2, "roundsd", "movq", uint64_t, 2)
SSE_ROUND(d_round_3, "roundsd", "movq", uint64_t, 3)
SSE_ROUND(d_round_8, "roundsd", "movq", uint64_t, 8)
SSE_ROUND(d_round_9, "roundsd", "movq", uint64_t, 9)
SSE_ROUND(d_round_10, "roundsd", "movq", uint64_t, 10)
SSE_ROUND(d_round_11, "roundsd", "movq", uint64_t, 11)

static uint32_t s_round(uint32_t a, int mode, int exact) {
    unsigned imm = rounding_control(mode) | (exact ? 0 : 8);
    switch (imm) {
    case 0: return s_round_0(a);
    case 1: return s_round_1(a);
    case 2: return s_round_2(a);
    case 3: return s_round_3(a);
    case 8: return s_round_8(a);
    case 9: return s_round_9(a);
    case 10: return s_round_10(a);
    default: return s_round_11(a);
    }
}

static uint64_t d_round(uint64_t a, int mode, int exact) {
    unsigned imm = rounding_control(mode) | (exact ? 0 : 8);
    switch (imm) {
    case 0: return d_round_0(a);
    case 1: return d_round_1(a);
    case 2: return d_round_2(a);
    case 3: return d_round_3(a);
    case 8: return d_round_8(a);
    case 9: return d_round_9(a);
    case 10: return d_round_10(a);
    default: return d_round_11(a);
    }
}

/* CVTSS2SI/CVTSD2SI with the MXCSR rounding; the register size selects 32
 * or 64 bits. */
static uint64_t s_to_int(uint32_t a, int width) {
    if (width == 32) {
        uint32_t r;
        __asm__ volatile("movd %1, %%xmm0\n\tcvtss2si %%xmm0, %0" : "=r"(r) : "r"(a) : "xmm0");
        return r;
    }
    uint64_t r;
    __asm__ volatile("movd %1, %%xmm0\n\tcvtss2si %%xmm0, %0" : "=r"(r) : "r"(a) : "xmm0");
    return r;
}

static uint64_t d_to_int(uint64_t a, int width) {
    if (width == 32) {
        uint32_t r;
        __asm__ volatile("movq %1, %%xmm0\n\tcvtsd2si %%xmm0, %0" : "=r"(r) : "r"(a) : "xmm0");
        return r;
    }
    uint64_t r;
    __asm__ volatile("movq %1, %%xmm0\n\tcvtsd2si %%xmm0, %0" : "=r"(r) : "r"(a) : "xmm0");
    return r;
}

static uint32_t int_to_s(uint64_t a, int width) {
    uint32_t r;
    if (width == 32) {
        uint32_t v = (uint32_t)a;
        __asm__ volatile("xorps %%xmm0, %%xmm0\n\tcvtsi2ssl %1, %%xmm0\n\tmovd %%xmm0, %0" : "=r"(r) : "r"(v) : "xmm0");
    } else {
        __asm__ volatile("xorps %%xmm0, %%xmm0\n\tcvtsi2ssq %1, %%xmm0\n\tmovd %%xmm0, %0" : "=r"(r) : "r"(a) : "xmm0");
    }
    return r;
}

static uint64_t int_to_d(uint64_t a, int width) {
    uint64_t r;
    if (width == 32) {
        uint32_t v = (uint32_t)a;
        __asm__ volatile("xorps %%xmm0, %%xmm0\n\tcvtsi2sdl %1, %%xmm0\n\tmovq %%xmm0, %0" : "=r"(r) : "r"(v) : "xmm0");
    } else {
        __asm__ volatile("xorps %%xmm0, %%xmm0\n\tcvtsi2sdq %1, %%xmm0\n\tmovq %%xmm0, %0" : "=r"(r) : "r"(a) : "xmm0");
    }
    return r;
}

/* UCOMISS/COMISS a, b: ZF PF CF = 111 unordered, 100 equal, 001 less,
 * 000 greater. */
static const char *order_of(unsigned char zf, unsigned char pf, unsigned char cf) {
    if (pf) return "un";
    if (zf) return "eq";
    if (cf) return "lt";
    return "gt";
}

#define SSE_COMPARE(name, insn, mov, type)                                                     \
    static const char *name(type a, type b) {                                                 \
        unsigned char zf, pf, cf;                                                             \
        __asm__ volatile(mov " %3, %%xmm0\n\t" mov " %4, %%xmm1\n\t" insn " %%xmm1, %%xmm0\n\t" \
                         "setz %0\n\tsetp %1\n\tsetc %2"                                       \
                         : "=q"(zf), "=q"(pf), "=q"(cf) : "r"(a), "r"(b) : "xmm0", "xmm1", "cc"); \
        return order_of(zf, pf, cf);                                                          \
    }

SSE_COMPARE(s_compare_quiet, "ucomiss", "movd", uint32_t)
SSE_COMPARE(s_compare_signaling, "comiss", "movd", uint32_t)
SSE_COMPARE(d_compare_quiet, "ucomisd", "movq", uint64_t)
SSE_COMPARE(d_compare_signaling, "comisd", "movq", uint64_t)

/* MINSS/MAXSS a, b: xmm0 = a (destination, first), xmm1 = b (source). */
SSE_BINARY(s_minx86, "minss", "movd", uint32_t)
SSE_BINARY(s_maxx86, "maxss", "movd", uint32_t)
SSE_BINARY(d_minx86, "minsd", "movq", uint64_t)
SSE_BINARY(d_maxx86, "maxsd", "movq", uint64_t)

/* F16C: VCVTPS2PH immediate bits 0-1 the mode as in MXCSR (bit 2 clear:
 * the immediate is used); VCVTPH2PS is exact. */
#define F16C_NARROW(name, imm)                                                              \
    __attribute__((target("f16c"))) static uint32_t name(uint32_t a) {                     \
        uint32_t r;                                                                        \
        __asm__ volatile("movd %1, %%xmm0\n\tvcvtps2ph $" #imm ", %%xmm0, %%xmm0\n\tmovd %%xmm0, %0" \
                         : "=r"(r) : "r"(a) : "xmm0");                                    \
        return r & 0xFFFF;                                                                 \
    }

F16C_NARROW(s_to_h_0, 0)
F16C_NARROW(s_to_h_1, 1)
F16C_NARROW(s_to_h_2, 2)
F16C_NARROW(s_to_h_3, 3)

static uint32_t s_to_h(uint32_t a, int mode) {
    switch (rounding_control(mode)) {
    case 0: return s_to_h_0(a);
    case 1: return s_to_h_1(a);
    case 2: return s_to_h_2(a);
    default: return s_to_h_3(a);
    }
}

__attribute__((target("f16c"))) static uint32_t h_to_s(uint32_t a) {
    uint32_t r;
    __asm__ volatile("movd %1, %%xmm0\n\tvcvtph2ps %%xmm0, %%xmm0\n\tmovd %%xmm0, %0" : "=r"(r) : "r"(a) : "xmm0");
    return r;
}

/* x87: operands enter by FLD from memory in their own format (m32, m64,
 * m80), results leave by FSTP in the result's format; arithmetic uses the
 * ST(0)-destination forms, which the AT&T operand-order quirk of GNU as does
 * not affect. */
static void x87_load(char format, u128 bits, struct x87_image *image) {
    *image = to_image(bits);
    switch (format) {
    case 's': __asm__ volatile("flds %0" : : "m"(*image)); break;
    case 'd': __asm__ volatile("fldl %0" : : "m"(*image)); break;
    default: __asm__ volatile("fldt %0" : : "m"(*image)); break;
    }
}

static u128 x87_store(char format) {
    struct x87_image image;
    memset(&image, 0, sizeof image);
    switch (format) {
    case 's': __asm__ volatile("fstps %0" : "=m"(image)); break;
    case 'd': __asm__ volatile("fstpl %0" : "=m"(image)); break;
    default: __asm__ volatile("fstpt %0" : "=m"(image)); break;
    }
    return from_image(&image);
}

static void x87_pop(void) {
    __asm__ volatile("fstp %st(0)");
}

static struct outcome x87_operation(const char *op, char format, u128 a, u128 b) {
    struct outcome out = {0, NULL, 0};
    struct x87_image ia, ib;
    int binary = strcmp(op, "sqrt") != 0 && strcmp(op, "rintx") != 0;
    if (binary) x87_load(format, b, &ib);
    x87_load(format, a, &ia);
    if (strcmp(op, "add") == 0) __asm__ volatile("fadd %st(1), %st");
    else if (strcmp(op, "sub") == 0) __asm__ volatile("fsub %st(1), %st");
    else if (strcmp(op, "mul") == 0) __asm__ volatile("fmul %st(1), %st");
    else if (strcmp(op, "div") == 0) __asm__ volatile("fdiv %st(1), %st");
    else if (strcmp(op, "sqrt") == 0) __asm__ volatile("fsqrt");
    else if (strcmp(op, "rintx") == 0) __asm__ volatile("frndint");
    else if (strcmp(op, "rem") == 0) {
        __asm__ volatile("1:\n\tfprem1\n\tfnstsw %%ax\n\ttestw $0x400, %%ax\n\tjnz 1b" : : : "ax", "cc");
    } else {
        fprintf(stderr, "float_oracle: no x87 %s\n", op);
        exit(2);
    }
    out.bits = x87_store(format);
    if (binary) x87_pop();
    out.flags = x87_flags();
    return out;
}

static const char *x87_compare(u128 a, u128 b, int signaling) {
    struct x87_image ia, ib;
    unsigned char zf, pf, cf;
    x87_load('x', b, &ib);
    x87_load('x', a, &ia);
    if (signaling) {
        __asm__ volatile("fcomip %%st(1), %%st\n\tsetz %0\n\tsetp %1\n\tsetc %2" : "=q"(zf), "=q"(pf), "=q"(cf) : : "cc");
    } else {
        __asm__ volatile("fucomip %%st(1), %%st\n\tsetz %0\n\tsetp %1\n\tsetc %2" : "=q"(zf), "=q"(pf), "=q"(cf) : : "cc");
    }
    x87_pop();
    return order_of(zf, pf, cf);
}

static u128 x87_to_int(u128 a, int width) {
    struct x87_image ia;
    int64_t r64 = 0;
    int32_t r32 = 0;
    int16_t r16 = 0;
    x87_load('x', a, &ia);
    if (width == 16) {
        __asm__ volatile("fistps %0" : "=m"(r16));
        return (uint16_t)r16;
    }
    if (width == 32) {
        __asm__ volatile("fistpl %0" : "=m"(r32));
        return (uint32_t)r32;
    }
    __asm__ volatile("fistpll %0" : "=m"(r64));
    return (uint64_t)r64;
}

static u128 int_to_x87(uint64_t a, int width) {
    int16_t v16 = (int16_t)a;
    int32_t v32 = (int32_t)a;
    int64_t v64 = (int64_t)a;
    if (width == 16) __asm__ volatile("filds %0" : : "m"(v16));
    else if (width == 32) __asm__ volatile("fildl %0" : : "m"(v32));
    else __asm__ volatile("fildll %0" : : "m"(v64));
    return x87_store('x');
}

static struct outcome compute(const char *op, char format, int mode, u128 a, u128 b, u128 c, const char *aux) {
    struct outcome out = {0, NULL, 0};
    set_mode(mode);
    int x87 = format == 'x' || strcmp(op, "rem") == 0 || (strcmp(op, "cvt") == 0 && aux[0] == 'x') ||
              (strcmp(op, "fromint") == 0 && format == 'x');
    sse_clear();
    x87_clear();
    if (x87) {
        if (strcmp(op, "cvt") == 0) {
            struct x87_image image;
            x87_load(format, a, &image);
            out.bits = x87_store(aux[0]);
        } else if (strcmp(op, "cmpq") == 0 || strcmp(op, "cmps") == 0) {
            out.order = x87_compare(a, b, op[3] == 's');
        } else if (strcmp(op, "toint") == 0) {
            out.bits = x87_to_int(a, integer_width(aux));
        } else if (strcmp(op, "fromint") == 0) {
            out.bits = int_to_x87((uint64_t)a, integer_width(aux));
        } else {
            out = x87_operation(op, format, a, b);
        }
        out.flags = x87_flags();
        return out;
    }
    int single = format == 's';
    uint32_t a32 = (uint32_t)a, b32 = (uint32_t)b, c32 = (uint32_t)c;
    uint64_t a64 = (uint64_t)a, b64 = (uint64_t)b, c64 = (uint64_t)c;
    if (strcmp(op, "add") == 0) out.bits = single ? s_add(a32, b32) : d_add(a64, b64);
    else if (strcmp(op, "sub") == 0) out.bits = single ? s_sub(a32, b32) : d_sub(a64, b64);
    else if (strcmp(op, "mul") == 0) out.bits = single ? s_mul(a32, b32) : d_mul(a64, b64);
    else if (strcmp(op, "div") == 0) out.bits = single ? s_div(a32, b32) : d_div(a64, b64);
    else if (strcmp(op, "fma") == 0) out.bits = single ? s_fma(a32, b32, c32) : d_fma(a64, b64, c64);
    else if (strcmp(op, "sqrt") == 0) out.bits = single ? s_sqrt(a32) : d_sqrt(a64);
    else if (strcmp(op, "rint") == 0) out.bits = single ? s_round(a32, mode, 0) : d_round(a64, mode, 0);
    else if (strcmp(op, "rintx") == 0) out.bits = single ? s_round(a32, mode, 1) : d_round(a64, mode, 1);
    else if (strcmp(op, "cmpq") == 0) out.order = single ? s_compare_quiet(a32, b32) : d_compare_quiet(a64, b64);
    else if (strcmp(op, "cmps") == 0) out.order = single ? s_compare_signaling(a32, b32) : d_compare_signaling(a64, b64);
    else if (strcmp(op, "minx86") == 0) out.bits = single ? s_minx86(a32, b32) : d_minx86(a64, b64);
    else if (strcmp(op, "maxx86") == 0) out.bits = single ? s_maxx86(a32, b32) : d_maxx86(a64, b64);
    else if (strcmp(op, "toint") == 0) out.bits = single ? s_to_int(a32, integer_width(aux)) : d_to_int(a64, integer_width(aux));
    else if (strcmp(op, "fromint") == 0) out.bits = single ? int_to_s(a64, integer_width(aux)) : int_to_d(a64, integer_width(aux));
    else if (strcmp(op, "cvt") == 0) {
        if (format == 's' && aux[0] == 'd') out.bits = s_to_d(a32);
        else if (format == 'd' && aux[0] == 's') out.bits = d_to_s(a64);
        else if (format == 's' && aux[0] == 'h') out.bits = s_to_h(a32, mode);
        else if (format == 'h' && aux[0] == 's') out.bits = h_to_s(a32);
        else {
            fprintf(stderr, "float_oracle: no conversion %c to %s\n", format, aux);
            exit(2);
        }
    } else {
        fprintf(stderr, "float_oracle: no operation %s\n", op);
        exit(2);
    }
    out.flags = sse_flags();
    return out;
}

#elif defined(__aarch64__)

/* FPCR.RMode bits 22-23: 00 nearest, 01 upward, 10 downward, 11 toward
 * zero; DN (bit 25) and FZ (bit 24) clear, traps disabled. FPSR cumulative
 * flags IOC, DZC, OFC, UFC, IXC are bits 0-4, number.hpp's order. */
static void set_mode(int mode) {
    uint64_t rmode = 0;
    switch (mode) {
    case mode_ne: rmode = 0; break;
    case mode_up: rmode = 1; break;
    case mode_dn: rmode = 2; break;
    case mode_tz: rmode = 3; break;
    default: rmode = 0; break; /* nearest away exists only as FCVTA* and FRINTA */
    }
    uint64_t fpcr = rmode << 22;
    __asm__ volatile("msr fpcr, %0" : : "r"(fpcr));
}

static void fp_clear(void) {
    __asm__ volatile("msr fpsr, xzr");
}

static unsigned fp_flags(void) {
    uint64_t fpsr = 0;
    __asm__ volatile("mrs %0, fpsr" : "=r"(fpsr));
    return (unsigned)(fpsr & 0x1F);
}

#define A64_BINARY(name, insn, reg, gpr, type)                                                   \
    static type name(type a, type b) {                                                          \
        type r;                                                                                 \
        __asm__ volatile("fmov " reg "0, %" gpr "1\n\tfmov " reg "1, %" gpr "2\n\t" insn " " reg "0, " reg "0, " reg "1\n\t" \
                         "fmov %" gpr "0, " reg "0"                                             \
                         : "=r"(r) : "r"(a), "r"(b) : "v0", "v1");                             \
        return r;                                                                               \
    }

A64_BINARY(s_add, "fadd", "s", "w", uint32_t)
A64_BINARY(s_sub, "fsub", "s", "w", uint32_t)
A64_BINARY(s_mul, "fmul", "s", "w", uint32_t)
A64_BINARY(s_div, "fdiv", "s", "w", uint32_t)
A64_BINARY(d_add, "fadd", "d", "x", uint64_t)
A64_BINARY(d_sub, "fsub", "d", "x", uint64_t)
A64_BINARY(d_mul, "fmul", "d", "x", uint64_t)
A64_BINARY(d_div, "fdiv", "d", "x", uint64_t)

/* FMADD r = c + a * b. */
#define A64_FMA(name, reg, gpr, type)                                                            \
    static type name(type a, type b, type c) {                                                  \
        type r;                                                                                 \
        __asm__ volatile("fmov " reg "0, %" gpr "1\n\tfmov " reg "1, %" gpr "2\n\tfmov " reg "2, %" gpr "3\n\t" \
                         "fmadd " reg "0, " reg "0, " reg "1, " reg "2\n\tfmov %" gpr "0, " reg "0" \
                         : "=r"(r) : "r"(a), "r"(b), "r"(c) : "v0", "v1", "v2");               \
        return r;                                                                               \
    }

A64_FMA(s_fma, "s", "w", uint32_t)
A64_FMA(d_fma, "d", "x", uint64_t)

#define A64_UNARY(name, insn, reg_out, reg_in, gpr_out, gpr_in, type_out, type_in)               \
    static type_out name(type_in a) {                                                           \
        type_out r;                                                                             \
        __asm__ volatile("fmov " reg_in "0, %" gpr_in "1\n\t" insn " " reg_out "1, " reg_in "0\n\t" \
                         "fmov %" gpr_out "0, " reg_out "1"                                     \
                         : "=r"(r) : "r"(a) : "v0", "v1");                                     \
        return r;                                                                               \
    }

A64_UNARY(s_sqrt, "fsqrt", "s", "s", "w", "w", uint32_t, uint32_t)
A64_UNARY(d_sqrt, "fsqrt", "d", "d", "x", "x", uint64_t, uint64_t)
A64_UNARY(s_rintx, "frintx", "s", "s", "w", "w", uint32_t, uint32_t)
A64_UNARY(d_rintx, "frintx", "d", "d", "x", "x", uint64_t, uint64_t)
A64_UNARY(s_frintn, "frintn", "s", "s", "w", "w", uint32_t, uint32_t)
A64_UNARY(s_frintz, "frintz", "s", "s", "w", "w", uint32_t, uint32_t)
A64_UNARY(s_frintp, "frintp", "s", "s", "w", "w", uint32_t, uint32_t)
A64_UNARY(s_frintm, "frintm", "s", "s", "w", "w", uint32_t, uint32_t)
A64_UNARY(s_frinta, "frinta", "s", "s", "w", "w", uint32_t, uint32_t)
A64_UNARY(d_frintn, "frintn", "d", "d", "x", "x", uint64_t, uint64_t)
A64_UNARY(d_frintz, "frintz", "d", "d", "x", "x", uint64_t, uint64_t)
A64_UNARY(d_frintp, "frintp", "d", "d", "x", "x", uint64_t, uint64_t)
A64_UNARY(d_frintm, "frintm", "d", "d", "x", "x", uint64_t, uint64_t)
A64_UNARY(d_frinta, "frinta", "d", "d", "x", "x", uint64_t, uint64_t)
A64_UNARY(s_to_d, "fcvt", "d", "s", "x", "w", uint64_t, uint32_t)
A64_UNARY(d_to_s, "fcvt", "s", "d", "w", "x", uint32_t, uint64_t)
/* binary16 travels in the low 16 bits of an S register: FMOV between a
 * general register and an H register needs FEAT_FP16, which the Armv8.0
 * baseline lacks, while a write to H zeroes the rest of the register. */
static uint32_t s_to_h(uint32_t a) {
    uint32_t r;
    __asm__ volatile("fmov s0, %w1\n\tfcvt h1, s0\n\tfmov %w0, s1" : "=r"(r) : "r"(a) : "v0", "v1");
    return r;
}

static uint32_t d_to_h(uint64_t a) {
    uint32_t r;
    __asm__ volatile("fmov d0, %x1\n\tfcvt h1, d0\n\tfmov %w0, s1" : "=r"(r) : "r"(a) : "v0", "v1");
    return r;
}

static uint32_t h_to_s(uint32_t a) {
    uint32_t r;
    __asm__ volatile("fmov s0, %w1\n\tfcvt s1, h0\n\tfmov %w0, s1" : "=r"(r) : "r"(a) : "v0", "v1");
    return r;
}

static uint64_t h_to_d(uint32_t a) {
    uint64_t r;
    __asm__ volatile("fmov s0, %w1\n\tfcvt d1, h0\n\tfmov %x0, d1" : "=r"(r) : "r"(a) : "v0", "v1");
    return r;
}

/* Float to integer: one instruction per rounding (N nearest even, A nearest
 * away, P upward, M downward, Z toward zero), signed S or unsigned U. */
#define A64_TO_INT(name, insn, reg, gpr_out, gpr_in, type_out, type_in)                          \
    static type_out name(type_in a) {                                                           \
        type_out r;                                                                             \
        __asm__ volatile("fmov " reg "0, %" gpr_in "1\n\t" insn " %" gpr_out "0, " reg "0"    \
                         : "=r"(r) : "r"(a) : "v0");                                           \
        return r;                                                                               \
    }

#define A64_TO_INT_SET(prefix, reg, gpr_in, type_in)                                              \
    A64_TO_INT(prefix##_ns32, "fcvtns", reg, "w", gpr_in, uint32_t, type_in)                    \
    A64_TO_INT(prefix##_as32, "fcvtas", reg, "w", gpr_in, uint32_t, type_in)                    \
    A64_TO_INT(prefix##_ps32, "fcvtps", reg, "w", gpr_in, uint32_t, type_in)                    \
    A64_TO_INT(prefix##_ms32, "fcvtms", reg, "w", gpr_in, uint32_t, type_in)                    \
    A64_TO_INT(prefix##_zs32, "fcvtzs", reg, "w", gpr_in, uint32_t, type_in)                    \
    A64_TO_INT(prefix##_nu32, "fcvtnu", reg, "w", gpr_in, uint32_t, type_in)                    \
    A64_TO_INT(prefix##_au32, "fcvtau", reg, "w", gpr_in, uint32_t, type_in)                    \
    A64_TO_INT(prefix##_pu32, "fcvtpu", reg, "w", gpr_in, uint32_t, type_in)                    \
    A64_TO_INT(prefix##_mu32, "fcvtmu", reg, "w", gpr_in, uint32_t, type_in)                    \
    A64_TO_INT(prefix##_zu32, "fcvtzu", reg, "w", gpr_in, uint32_t, type_in)                    \
    A64_TO_INT(prefix##_ns64, "fcvtns", reg, "x", gpr_in, uint64_t, type_in)                    \
    A64_TO_INT(prefix##_as64, "fcvtas", reg, "x", gpr_in, uint64_t, type_in)                    \
    A64_TO_INT(prefix##_ps64, "fcvtps", reg, "x", gpr_in, uint64_t, type_in)                    \
    A64_TO_INT(prefix##_ms64, "fcvtms", reg, "x", gpr_in, uint64_t, type_in)                    \
    A64_TO_INT(prefix##_zs64, "fcvtzs", reg, "x", gpr_in, uint64_t, type_in)                    \
    A64_TO_INT(prefix##_nu64, "fcvtnu", reg, "x", gpr_in, uint64_t, type_in)                    \
    A64_TO_INT(prefix##_au64, "fcvtau", reg, "x", gpr_in, uint64_t, type_in)                    \
    A64_TO_INT(prefix##_pu64, "fcvtpu", reg, "x", gpr_in, uint64_t, type_in)                    \
    A64_TO_INT(prefix##_mu64, "fcvtmu", reg, "x", gpr_in, uint64_t, type_in)                    \
    A64_TO_INT(prefix##_zu64, "fcvtzu", reg, "x", gpr_in, uint64_t, type_in)

A64_TO_INT_SET(s, "s", "w", uint32_t)
A64_TO_INT_SET(d, "d", "x", uint64_t)

#define TO_INT_DISPATCH(prefix, a, mode, is_signed, width)                                         \
    do {                                                                                          \
        if (width == 32) {                                                                        \
            if (is_signed) {                                                                      \
                switch (mode) {                                                                   \
                case mode_ne: return prefix##_ns32(a);                                            \
                case mode_na: return prefix##_as32(a);                                            \
                case mode_up: return prefix##_ps32(a);                                            \
                case mode_dn: return prefix##_ms32(a);                                            \
                default: return prefix##_zs32(a);                                                 \
                }                                                                                 \
            }                                                                                     \
            switch (mode) {                                                                       \
            case mode_ne: return prefix##_nu32(a);                                                \
            case mode_na: return prefix##_au32(a);                                                \
            case mode_up: return prefix##_pu32(a);                                                \
            case mode_dn: return prefix##_mu32(a);                                                \
            default: return prefix##_zu32(a);                                                     \
            }                                                                                     \
        }                                                                                         \
        if (is_signed) {                                                                          \
            switch (mode) {                                                                       \
            case mode_ne: return prefix##_ns64(a);                                                \
            case mode_na: return prefix##_as64(a);                                                \
            case mode_up: return prefix##_ps64(a);                                                \
            case mode_dn: return prefix##_ms64(a);                                                \
            default: return prefix##_zs64(a);                                                     \
            }                                                                                     \
        }                                                                                         \
        switch (mode) {                                                                           \
        case mode_ne: return prefix##_nu64(a);                                                    \
        case mode_na: return prefix##_au64(a);                                                    \
        case mode_up: return prefix##_pu64(a);                                                    \
        case mode_dn: return prefix##_mu64(a);                                                    \
        default: return prefix##_zu64(a);                                                         \
        }                                                                                         \
    } while (0)

static uint64_t s_to_int(uint32_t a, int mode, int is_signed, int width) {
    TO_INT_DISPATCH(s, a, mode, is_signed, width);
}

static uint64_t d_to_int(uint64_t a, int mode, int is_signed, int width) {
    TO_INT_DISPATCH(d, a, mode, is_signed, width);
}

/* SCVTF/UCVTF with the FPCR rounding. */
#define A64_FROM_INT(name, insn, reg, gpr_out, gpr_in, type_out, type_in)                         \
    static type_out name(type_in a) {                                                           \
        type_out r;                                                                             \
        __asm__ volatile(insn " " reg "0, %" gpr_in "1\n\tfmov %" gpr_out "0, " reg "0"        \
                         : "=r"(r) : "r"(a) : "v0");                                           \
        return r;                                                                               \
    }

A64_FROM_INT(s_from_s32, "scvtf", "s", "w", "w", uint32_t, uint32_t)
A64_FROM_INT(s_from_u32, "ucvtf", "s", "w", "w", uint32_t, uint32_t)
A64_FROM_INT(s_from_s64, "scvtf", "s", "w", "x", uint32_t, uint64_t)
A64_FROM_INT(s_from_u64, "ucvtf", "s", "w", "x", uint32_t, uint64_t)
A64_FROM_INT(d_from_s32, "scvtf", "d", "x", "w", uint64_t, uint32_t)
A64_FROM_INT(d_from_u32, "ucvtf", "d", "x", "w", uint64_t, uint32_t)
A64_FROM_INT(d_from_s64, "scvtf", "d", "x", "x", uint64_t, uint64_t)
A64_FROM_INT(d_from_u64, "ucvtf", "d", "x", "x", uint64_t, uint64_t)

/* FCMP/FCMPE then NZCV: 0110 equal, 1000 less, 0010 greater, 0011
 * unordered. */
#define A64_COMPARE(name, insn, reg, gpr, type)                                                   \
    static const char *name(type a, type b) {                                                   \
        uint64_t nzcv;                                                                          \
        __asm__ volatile("fmov " reg "0, %" gpr "1\n\tfmov " reg "1, %" gpr "2\n\t" insn " " reg "0, " reg "1\n\t" \
                         "mrs %0, nzcv"                                                         \
                         : "=r"(nzcv) : "r"(a), "r"(b) : "v0", "v1", "cc");                    \
        unsigned bits = (unsigned)(nzcv >> 28) & 15;                                            \
        if (bits == 3) return "un";                                                             \
        if (bits == 6) return "eq";                                                             \
        if (bits == 8) return "lt";                                                             \
        return "gt";                                                                            \
    }

A64_COMPARE(s_compare_quiet, "fcmp", "s", "w", uint32_t)
A64_COMPARE(s_compare_signaling, "fcmpe", "s", "w", uint32_t)
A64_COMPARE(d_compare_quiet, "fcmp", "d", "x", uint64_t)
A64_COMPARE(d_compare_signaling, "fcmpe", "d", "x", uint64_t)

/* FMINNM/FMAXNM are IEEE 754-2008 minNum/maxNum; FMIN/FMAX propagate NaNs
 * (754-2019 minimum/maximum); all order -0 below +0. */
A64_BINARY(s_minnum, "fminnm", "s", "w", uint32_t)
A64_BINARY(s_maxnum, "fmaxnm", "s", "w", uint32_t)
A64_BINARY(s_minimum, "fmin", "s", "w", uint32_t)
A64_BINARY(s_maximum, "fmax", "s", "w", uint32_t)
A64_BINARY(d_minnum, "fminnm", "d", "x", uint64_t)
A64_BINARY(d_maxnum, "fmaxnm", "d", "x", uint64_t)
A64_BINARY(d_minimum, "fmin", "d", "x", uint64_t)
A64_BINARY(d_maximum, "fmax", "d", "x", uint64_t)

/* binary16 arithmetic: FEAT_FP16 instructions, enabled for the assembler
 * by the directive at the start of each statement. */
#define FP16 ".arch_extension fp16\n\t"

#define H_BINARY(name, insn)                                                                     \
    static uint32_t name(uint32_t a, uint32_t b) {                                              \
        uint32_t r;                                                                             \
        __asm__ volatile(FP16 "fmov h0, %w1\n\tfmov h1, %w2\n\t" insn " h0, h0, h1\n\tfmov %w0, h0" \
                         : "=r"(r) : "r"(a), "r"(b) : "v0", "v1");                             \
        return r & 0xFFFF;                                                                      \
    }

H_BINARY(h_add, "fadd")
H_BINARY(h_sub, "fsub")
H_BINARY(h_mul, "fmul")
H_BINARY(h_div, "fdiv")
H_BINARY(h_minnum, "fminnm")
H_BINARY(h_maxnum, "fmaxnm")
H_BINARY(h_minimum, "fmin")
H_BINARY(h_maximum, "fmax")

static uint32_t h_fma(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t r;
    __asm__ volatile(FP16 "fmov h0, %w1\n\tfmov h1, %w2\n\tfmov h2, %w3\n\tfmadd h0, h0, h1, h2\n\tfmov %w0, h0"
                     : "=r"(r) : "r"(a), "r"(b), "r"(c) : "v0", "v1", "v2");
    return r & 0xFFFF;
}

#define H_UNARY(name, insn)                                                                      \
    static uint32_t name(uint32_t a) {                                                          \
        uint32_t r;                                                                             \
        __asm__ volatile(FP16 "fmov h0, %w1\n\t" insn " h1, h0\n\tfmov %w0, h1"                \
                         : "=r"(r) : "r"(a) : "v0", "v1");                                     \
        return r & 0xFFFF;                                                                      \
    }

H_UNARY(h_sqrt, "fsqrt")
H_UNARY(h_rintx, "frintx")
H_UNARY(h_frintn, "frintn")
H_UNARY(h_frinta, "frinta")
H_UNARY(h_frintp, "frintp")
H_UNARY(h_frintm, "frintm")
H_UNARY(h_frintz, "frintz")

#define H_COMPARE(name, insn)                                                                    \
    static const char *name(uint32_t a, uint32_t b) {                                           \
        uint64_t nzcv;                                                                          \
        __asm__ volatile(FP16 "fmov h0, %w1\n\tfmov h1, %w2\n\t" insn " h0, h1\n\tmrs %0, nzcv" \
                         : "=r"(nzcv) : "r"(a), "r"(b) : "v0", "v1", "cc");                    \
        unsigned bits = (unsigned)(nzcv >> 28) & 15;                                            \
        if (bits == 3) return "un";                                                             \
        if (bits == 6) return "eq";                                                             \
        if (bits == 8) return "lt";                                                             \
        return "gt";                                                                            \
    }

H_COMPARE(h_compare_quiet, "fcmp")
H_COMPARE(h_compare_signaling, "fcmpe")

#define H_TO_INT(name, insn, gpr_out, type_out)                                                  \
    static type_out name(uint32_t a) {                                                          \
        type_out r;                                                                             \
        __asm__ volatile(FP16 "fmov h0, %w1\n\t" insn " %" gpr_out "0, h0"                     \
                         : "=r"(r) : "r"(a) : "v0");                                           \
        return r;                                                                               \
    }

H_TO_INT(h_ns32, "fcvtns", "w", uint32_t)
H_TO_INT(h_as32, "fcvtas", "w", uint32_t)
H_TO_INT(h_ps32, "fcvtps", "w", uint32_t)
H_TO_INT(h_ms32, "fcvtms", "w", uint32_t)
H_TO_INT(h_zs32, "fcvtzs", "w", uint32_t)
H_TO_INT(h_nu32, "fcvtnu", "w", uint32_t)
H_TO_INT(h_au32, "fcvtau", "w", uint32_t)
H_TO_INT(h_pu32, "fcvtpu", "w", uint32_t)
H_TO_INT(h_mu32, "fcvtmu", "w", uint32_t)
H_TO_INT(h_zu32, "fcvtzu", "w", uint32_t)
H_TO_INT(h_ns64, "fcvtns", "x", uint64_t)
H_TO_INT(h_as64, "fcvtas", "x", uint64_t)
H_TO_INT(h_ps64, "fcvtps", "x", uint64_t)
H_TO_INT(h_ms64, "fcvtms", "x", uint64_t)
H_TO_INT(h_zs64, "fcvtzs", "x", uint64_t)
H_TO_INT(h_nu64, "fcvtnu", "x", uint64_t)
H_TO_INT(h_au64, "fcvtau", "x", uint64_t)
H_TO_INT(h_pu64, "fcvtpu", "x", uint64_t)
H_TO_INT(h_mu64, "fcvtmu", "x", uint64_t)
H_TO_INT(h_zu64, "fcvtzu", "x", uint64_t)

static uint64_t h_to_int(uint32_t a, int mode, int is_signed, int width) {
    TO_INT_DISPATCH(h, a, mode, is_signed, width);
}

#define H_FROM_INT(name, insn, gpr_in, type_in)                                                  \
    static uint32_t name(type_in a) {                                                           \
        uint32_t r;                                                                             \
        __asm__ volatile(FP16 insn " h0, %" gpr_in "1\n\tfmov %w0, h0"                         \
                         : "=r"(r) : "r"(a) : "v0");                                           \
        return r & 0xFFFF;                                                                      \
    }

H_FROM_INT(h_from_s32, "scvtf", "w", uint32_t)
H_FROM_INT(h_from_u32, "ucvtf", "w", uint32_t)
H_FROM_INT(h_from_s64, "scvtf", "x", uint64_t)
H_FROM_INT(h_from_u64, "ucvtf", "x", uint64_t)

static uint32_t h_rint(uint32_t a, int mode) {
    switch (mode) {
    case mode_ne: return h_frintn(a);
    case mode_na: return h_frinta(a);
    case mode_up: return h_frintp(a);
    case mode_dn: return h_frintm(a);
    default: return h_frintz(a);
    }
}

/* Flags and rounding as for the other formats (set_mode, fp_clear and
 * fp_flags, called by compute). */
static struct outcome compute_fp16(const char *op, int mode, u128 wide_a, u128 wide_b, u128 wide_c, const char *aux) {
    uint32_t a = (uint32_t)wide_a, b = (uint32_t)wide_b, c = (uint32_t)wide_c;
    struct outcome out = {0, NULL, 0};
    int is_signed = aux[0] == 's';
    int width = aux[0] == '-' ? 0 : integer_width(aux);
    if (strcmp(op, "add") == 0) out.bits = h_add(a, b);
    else if (strcmp(op, "sub") == 0) out.bits = h_sub(a, b);
    else if (strcmp(op, "mul") == 0) out.bits = h_mul(a, b);
    else if (strcmp(op, "div") == 0) out.bits = h_div(a, b);
    else if (strcmp(op, "fma") == 0) out.bits = h_fma(a, b, c);
    else if (strcmp(op, "sqrt") == 0) out.bits = h_sqrt(a);
    else if (strcmp(op, "rint") == 0) out.bits = h_rint(a, mode);
    else if (strcmp(op, "rintx") == 0) out.bits = h_rintx(a);
    else if (strcmp(op, "cmpq") == 0) out.order = h_compare_quiet(a, b);
    else if (strcmp(op, "cmps") == 0) out.order = h_compare_signaling(a, b);
    else if (strcmp(op, "minnum") == 0) out.bits = h_minnum(a, b);
    else if (strcmp(op, "maxnum") == 0) out.bits = h_maxnum(a, b);
    else if (strcmp(op, "minimum") == 0) out.bits = h_minimum(a, b);
    else if (strcmp(op, "maximum") == 0) out.bits = h_maximum(a, b);
    else if (strcmp(op, "toint") == 0) out.bits = h_to_int(a, mode, is_signed, width);
    else if (strcmp(op, "fromint") == 0) {
        if (width == 32) out.bits = is_signed ? h_from_s32(a) : h_from_u32(a);
        else out.bits = is_signed ? h_from_s64((uint64_t)wide_a) : h_from_u64((uint64_t)wide_a);
    } else {
        fprintf(stderr, "float_oracle: no binary16 operation %s\n", op);
        exit(2);
    }
    return out;
}

static uint32_t s_rint(uint32_t a, int mode) {
    switch (mode) {
    case mode_ne: return s_frintn(a);
    case mode_na: return s_frinta(a);
    case mode_up: return s_frintp(a);
    case mode_dn: return s_frintm(a);
    default: return s_frintz(a);
    }
}

static uint64_t d_rint(uint64_t a, int mode) {
    switch (mode) {
    case mode_ne: return d_frintn(a);
    case mode_na: return d_frinta(a);
    case mode_up: return d_frintp(a);
    case mode_dn: return d_frintm(a);
    default: return d_frintz(a);
    }
}

static struct outcome compute(const char *op, char format, int mode, u128 a, u128 b, u128 c, const char *aux) {
    struct outcome out = {0, NULL, 0};
    set_mode(mode);
    fp_clear();
    if (format == 'h' && strcmp(op, "cvt") != 0) {
        out = compute_fp16(op, mode, a, b, c, aux);
        out.flags = fp_flags();
        return out;
    }
    int single = format == 's';
    uint32_t a32 = (uint32_t)a, b32 = (uint32_t)b, c32 = (uint32_t)c;
    uint64_t a64 = (uint64_t)a, b64 = (uint64_t)b, c64 = (uint64_t)c;
    int is_signed = aux[0] == 's';
    int width = aux[0] == '-' ? 0 : integer_width(aux);
    if (strcmp(op, "add") == 0) out.bits = single ? s_add(a32, b32) : d_add(a64, b64);
    else if (strcmp(op, "sub") == 0) out.bits = single ? s_sub(a32, b32) : d_sub(a64, b64);
    else if (strcmp(op, "mul") == 0) out.bits = single ? s_mul(a32, b32) : d_mul(a64, b64);
    else if (strcmp(op, "div") == 0) out.bits = single ? s_div(a32, b32) : d_div(a64, b64);
    else if (strcmp(op, "fma") == 0) out.bits = single ? s_fma(a32, b32, c32) : d_fma(a64, b64, c64);
    else if (strcmp(op, "sqrt") == 0) out.bits = single ? s_sqrt(a32) : d_sqrt(a64);
    else if (strcmp(op, "rint") == 0) out.bits = single ? s_rint(a32, mode) : d_rint(a64, mode);
    else if (strcmp(op, "rintx") == 0) out.bits = single ? s_rintx(a32) : d_rintx(a64);
    else if (strcmp(op, "cmpq") == 0) out.order = single ? s_compare_quiet(a32, b32) : d_compare_quiet(a64, b64);
    else if (strcmp(op, "cmps") == 0) out.order = single ? s_compare_signaling(a32, b32) : d_compare_signaling(a64, b64);
    else if (strcmp(op, "minnum") == 0) out.bits = single ? s_minnum(a32, b32) : d_minnum(a64, b64);
    else if (strcmp(op, "maxnum") == 0) out.bits = single ? s_maxnum(a32, b32) : d_maxnum(a64, b64);
    else if (strcmp(op, "minimum") == 0) out.bits = single ? s_minimum(a32, b32) : d_minimum(a64, b64);
    else if (strcmp(op, "maximum") == 0) out.bits = single ? s_maximum(a32, b32) : d_maximum(a64, b64);
    else if (strcmp(op, "toint") == 0) out.bits = single ? s_to_int(a32, mode, is_signed, width) : d_to_int(a64, mode, is_signed, width);
    else if (strcmp(op, "fromint") == 0) {
        if (single) {
            if (width == 32) out.bits = is_signed ? s_from_s32(a32) : s_from_u32(a32);
            else out.bits = is_signed ? s_from_s64(a64) : s_from_u64(a64);
        } else {
            if (width == 32) out.bits = is_signed ? d_from_s32(a32) : d_from_u32(a32);
            else out.bits = is_signed ? d_from_s64(a64) : d_from_u64(a64);
        }
    } else if (strcmp(op, "cvt") == 0) {
        if (format == 's' && aux[0] == 'd') out.bits = s_to_d(a32);
        else if (format == 'd' && aux[0] == 's') out.bits = d_to_s(a64);
        else if (format == 's' && aux[0] == 'h') out.bits = s_to_h(a32) & 0xFFFF;
        else if (format == 'd' && aux[0] == 'h') out.bits = d_to_h(a64) & 0xFFFF;
        else if (format == 'h' && aux[0] == 's') out.bits = h_to_s(a32 & 0xFFFF);
        else if (format == 'h' && aux[0] == 'd') out.bits = h_to_d(a32 & 0xFFFF);
        else {
            fprintf(stderr, "float_oracle: no conversion %c to %s\n", format, aux);
            exit(2);
        }
    } else {
        fprintf(stderr, "float_oracle: no operation %s\n", op);
        exit(2);
    }
    out.flags = fp_flags();
    return out;
}

#endif

/* ---- Evaluation of a stream ---------------------------------------------------- */

static int mode_of(const char *name) {
    for (int i = 0; i < 5; i++) {
        if (strcmp(name, mode_names[i]) == 0) return i;
    }
    fprintf(stderr, "float_oracle: unknown mode %s\n", name);
    exit(2);
}

static void evaluate(void) {
    char line[512];
    while (fgets(line, sizeof line, stdin) != NULL) {
        if (line[0] == '#' || line[0] == '\n') {
            fputs(line, stdout);
            continue;
        }
        char op[16], format[4], mode[4], a[48], b[48], c[48], aux[8];
        if (sscanf(line, "%15s %3s %3s %47s %47s %47s %7s", op, format, mode, a, b, c, aux) != 7) {
            fprintf(stderr, "float_oracle: bad record %s", line);
            exit(2);
        }
        u128 va = a[0] == '-' ? 0 : parse_hex(a);
        u128 vb = b[0] == '-' ? 0 : parse_hex(b);
        u128 vc = c[0] == '-' ? 0 : parse_hex(c);
        struct outcome out = compute(op, format[0], mode_of(mode), va, vb, vc, aux);
        printf("%s %s %s %s %s %s %s ", op, format, mode, a, b, c, aux);
        if (out.order != NULL) {
            fputs(out.order, stdout);
        } else if (strcmp(op, "toint") == 0) {
            print_hex(out.bits, integer_width(aux) / 4);
        } else if (strcmp(op, "cvt") == 0) {
            print_hex(out.bits, format_digits(aux[0]));
        } else {
            print_hex(out.bits, format_digits(format[0]));
        }
        printf(" %02x\n", out.flags);
    }
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "generate-fp16") == 0) {
        printf("# float_oracle generate-fp16 %s\n", argv[2]);
        generate_fp16(atoi(argv[2]));
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "generate") == 0) {
        printf("# float_oracle generate %s\n", argv[2]);
        generate(atoi(argv[2]));
        return 0;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: float_oracle generate <count> | float_oracle generate-fp16 <count> | float_oracle\n");
        return 2;
    }
    evaluate();
    return 0;
}
