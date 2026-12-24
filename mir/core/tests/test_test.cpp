// Tests of MIR.Core `test`: `check` counting and its recording cap, the exact
// bytes `run_tests` writes, notes, the timing report, the generator against
// hand-traced reference steps, and the golden comparison against files this
// test writes into MIR_TEST_TMP. The deliberately failing cases live only in
// local tables run through a local sink; they never reach the program's own
// tables.

#include "mir/core/test.hpp"

#include "mir/core/os.hpp"

namespace mir::core {

// Defined in src/test_golden.cpp: check_golden with explicit directories, so
// this test can regenerate into and compare from MIR_TEST_TMP (a test cannot
// set its process's environment). The mangled name carries the parameter
// types, so a mismatch fails at the link.
void check_golden_at(Test& test, Bytes data_directory, Bytes regenerate_directory, Bytes name, Bytes actual, Site site);

namespace {

// ---- check ----------------------------------------------------------------

void test_check_counts(Test& test) {
    Test inner = {};
    check(inner, true, Site{"pass.cpp", 1});
    check(inner, true, Site{"pass.cpp", 2});
    MIR_CHECK(test, inner.checks == 2 && inner.failures == 0);
    // Failures up to the cap are recorded in order; later ones only count.
    u32 failing = test_failure_sites + 4;
    for (u32 line = 1; line <= failing; line += 1) {
        check(inner, false, Site{"fail.cpp", line});
        check(inner, true, Site{"pass.cpp", line});
    }
    MIR_CHECK(test, inner.checks == 2 + 2 * failing);
    MIR_CHECK(test, inner.failures == failing);
    bool recorded = true;
    for (u32 index = 0; index < test_failure_sites; index += 1) {
        const Site& site = inner.failure_sites[index];
        bool same_line = site.line == index + 1;
        bool same_file = site.file != nullptr && equal(literal("fail.cpp"), Bytes{reinterpret_cast<const u8*>(site.file), 8});
        recorded = recorded && same_line && same_file;
    }
    MIR_CHECK(test, recorded);
}

void test_check_cap_exact(Test& test) {
    // Exactly `test_failure_sites` failures: all recorded, none beyond.
    Test inner = {};
    for (u32 line = 1; line <= test_failure_sites; line += 1) {
        check(inner, false, Site{"cap.cpp", 100 + line});
    }
    MIR_CHECK(test, inner.failures == test_failure_sites);
    MIR_CHECK(test, inner.failure_sites[0].line == 101);
    MIR_CHECK(test, inner.failure_sites[test_failure_sites - 1].line == 100 + test_failure_sites);
    check(inner, false, Site{"cap.cpp", 999});
    MIR_CHECK(test, inner.failures == test_failure_sites + 1);
    MIR_CHECK(test, inner.failure_sites[test_failure_sites - 1].line == 100 + test_failure_sites);
}

// ---- run_tests ------------------------------------------------------------

// The local cases. Their sites are written out so the expected output does
// not depend on this file's path or line numbers.
void local_alpha_pass(Test& test) {
    check(test, true, Site{"local.cpp", 1});
}

void local_alpha_fail(Test& test) {
    check(test, true, Site{"local.cpp", 1});
    check(test, false, Site{"local.cpp", 0});
    check(test, false, Site{"local.cpp", 4294967295u});
}

void local_beta_pass(Test& test) {
    check(test, true, Site{"local.cpp", 2});
}

void local_name_seen(Test& test) {
    check(test, equal(test.name, literal("local_name_seen")), Site{"local.cpp", 3});
    check(test, test.checks == 1 && test.failures == 0, Site{"local.cpp", 4});
}

// Fails test_failure_sites + 2 times, at lines 1000, 1001, ...
void local_many_fail(Test& test) {
    for (u32 index = 0; index < test_failure_sites + 2; index += 1) {
        check(test, false, Site{"many.cpp", 1000 + index});
    }
}

const TestCase local_cases_first[] = {
    {"local_alpha_pass", local_alpha_pass},
    {"local_alpha_fail", local_alpha_fail},
    {"local_beta_pass", local_beta_pass},
};

const TestCase local_cases_second[] = {
    {"local_name_seen", local_name_seen},
    {"local_many_fail", local_many_fail},
};

const TestTable local_table_first = {local_cases_first, sizeof(local_cases_first) / sizeof(local_cases_first[0])};
const TestTable local_table_second = {local_cases_second, sizeof(local_cases_second) / sizeof(local_cases_second[0])};
const TestTable* const local_tables[] = {&local_table_first, &local_table_second};

// The sink's target: every write is appended while it fits; a write that does
// not fit sets `overflowed` and is dropped.
struct Capture {
    u8 bytes[2048];
    usize count;
    bool overflowed;
};

void capture_write(void* context, Bytes bytes) {
    Capture& capture = *static_cast<Capture*>(context);
    if (bytes.count > sizeof(capture.bytes) - capture.count) {
        capture.overflowed = true;
        return;
    }
    MutableBytes destination = {capture.bytes + capture.count, sizeof(capture.bytes) - capture.count};
    copy(destination, bytes);
    capture.count += bytes.count;
}

// Runs the local tables with `filter` and checks the output byte for byte and
// the returned failure count.
void check_run(Test& test, Bytes filter, Bytes expected, u32 expected_failed) {
    Capture capture = {};
    TestSink sink = {capture_write, &capture};
    Span<const TestTable* const> tables = {local_tables, sizeof(local_tables) / sizeof(local_tables[0])};
    u32 failed = run_tests(tables, filter, sink);
    Bytes written = {capture.bytes, capture.count};
    MIR_CHECK(test, !capture.overflowed);
    MIR_CHECK(test, failed == expected_failed);
    MIR_CHECK(test, equal(written, expected));
}

void test_run_filtered(Test& test) {
    check_run(test, literal("alpha"),
              literal("ok local_alpha_pass\n"
                      "FAIL local_alpha_fail\n"
                      "  at local.cpp:0\n"
                      "  at local.cpp:4294967295\n"
                      "1 passed, 1 failed\n"),
              1);
    // A filter matching inside a name, and one matching a whole name.
    check_run(test, literal("ta_p"), literal("ok local_beta_pass\n1 passed, 0 failed\n"), 0);
    check_run(test, literal("local_name_seen"), literal("ok local_name_seen\n1 passed, 0 failed\n"), 0);
    // A filter longer than every name, and one matching nothing.
    check_run(test, literal("local_alpha_pass_and_more"), literal("0 passed, 0 failed\n"), 0);
    check_run(test, literal("gamma"), literal("0 passed, 0 failed\n"), 0);
}

void test_run_all(Test& test) {
    check_run(test, literal(""),
              literal("ok local_alpha_pass\n"
                      "FAIL local_alpha_fail\n"
                      "  at local.cpp:0\n"
                      "  at local.cpp:4294967295\n"
                      "ok local_beta_pass\n"
                      "ok local_name_seen\n"
                      "FAIL local_many_fail\n"
                      "  at many.cpp:1000\n"
                      "  at many.cpp:1001\n"
                      "  at many.cpp:1002\n"
                      "  at many.cpp:1003\n"
                      "  at many.cpp:1004\n"
                      "  at many.cpp:1005\n"
                      "  at many.cpp:1006\n"
                      "  at many.cpp:1007\n"
                      "  at many.cpp:1008\n"
                      "  at many.cpp:1009\n"
                      "  at many.cpp:1010\n"
                      "  at many.cpp:1011\n"
                      "  at many.cpp:1012\n"
                      "  at many.cpp:1013\n"
                      "  at many.cpp:1014\n"
                      "  at many.cpp:1015\n"
                      "  and 2 more\n"
                      "3 passed, 2 failed\n"),
              2);
    // No tables at all.
    Capture capture = {};
    TestSink sink = {capture_write, &capture};
    Span<const TestTable* const> no_tables = {nullptr, 0};
    u32 failed = run_tests(no_tables, literal(""), sink);
    Bytes written = {capture.bytes, capture.count};
    MIR_CHECK(test, failed == 0);
    MIR_CHECK(test, equal(written, literal("0 passed, 0 failed\n")));
}

// ---- Notes ----------------------------------------------------------------

void local_note_pass(Test& test) {
    note(test, literal("first"));
    check(test, true, Site{"note.cpp", 1});
    note(test, literal("second"));
}

void local_note_fail(Test& test) {
    note(test, literal("why"));
    check(test, false, Site{"note.cpp", 7});
}

const TestCase local_note_cases[] = {
    {"local_note_pass", local_note_pass},
    {"local_note_fail", local_note_fail},
};

const TestTable local_note_table = {local_note_cases, sizeof(local_note_cases) / sizeof(local_note_cases[0])};
const TestTable* const local_note_tables[] = {&local_note_table};

// Notes come out as the test writes them, before its report line.
void test_notes(Test& test) {
    Capture capture = {};
    TestSink sink = {capture_write, &capture};
    Span<const TestTable* const> tables = {local_note_tables, 1};
    u32 failed = run_tests(tables, literal(""), sink);
    Bytes written = {capture.bytes, capture.count};
    MIR_CHECK(test, failed == 1);
    MIR_CHECK(test, equal(written, literal("  note first\n"
                                           "  note second\n"
                                           "ok local_note_pass\n"
                                           "  note why\n"
                                           "FAIL local_note_fail\n"
                                           "  at note.cpp:7\n"
                                           "1 passed, 1 failed\n")));
    // A Test built outside the runner has no sink: its notes go nowhere.
    Test inner = {};
    note(inner, literal("unheard"));
    MIR_CHECK(test, inner.checks == 0 && inner.failures == 0);
}

// ---- Timing ---------------------------------------------------------------

[[nodiscard]] Bytes bytes_of(const char* text) {
    usize count = 0;
    while (text[count] != 0) {
        count += 1;
    }
    Bytes bytes = {reinterpret_cast<const u8*>(text), count};
    return bytes;
}

[[nodiscard]] bool is_digit(u8 byte) {
    bool digit = byte >= '0' && byte <= '9';
    return digit;
}

// Whether `lines` is exactly one "<digits> <name>\n" per entry of `names`,
// in order.
[[nodiscard]] bool timing_lines(Bytes lines, const char* const* names, usize count) {
    usize at = 0;
    for (usize index = 0; index != count; ++index) {
        usize digits = 0;
        while (at != lines.count && is_digit(lines[at])) {
            at += 1;
            digits += 1;
        }
        if (digits == 0 || at == lines.count || lines[at] != ' ') {
            return false;
        }
        at += 1;
        Bytes name = bytes_of(names[index]);
        if (lines.count - at < name.count + 1) {
            return false;
        }
        Bytes found = {lines.data + at, name.count};
        if (!equal(found, name) || lines[at + name.count] != '\n') {
            return false;
        }
        at += name.count + 1;
    }
    bool complete = at == lines.count;
    return complete;
}

// The same report bytes and result as run_tests, and one timing line per
// test run, with and without a filter.
void check_timed(Test& test, Bytes filter, const char* const* names, usize count) {
    Capture plain = {};
    Capture timed = {};
    Capture timing = {};
    TestSink plain_sink = {capture_write, &plain};
    TestSink timed_sink = {capture_write, &timed};
    TestSink timing_sink = {capture_write, &timing};
    Span<const TestTable* const> tables = {local_tables, sizeof(local_tables) / sizeof(local_tables[0])};
    u32 failed_plain = run_tests(tables, filter, plain_sink);
    u32 failed_timed = run_tests_timed(tables, filter, timed_sink, timing_sink);
    Bytes plain_bytes = {plain.bytes, plain.count};
    Bytes timed_bytes = {timed.bytes, timed.count};
    Bytes timing_bytes = {timing.bytes, timing.count};
    MIR_CHECK(test, !plain.overflowed && !timed.overflowed && !timing.overflowed);
    MIR_CHECK(test, failed_plain == failed_timed);
    MIR_CHECK(test, equal(plain_bytes, timed_bytes));
    MIR_CHECK(test, timing_lines(timing_bytes, names, count));
}

const char* const all_local_names[5] = {"local_alpha_pass", "local_alpha_fail", "local_beta_pass", "local_name_seen", "local_many_fail"};
const char* const beta_local_names[1] = {"local_beta_pass"};

void test_run_timed(Test& test) {
    check_timed(test, literal(""), all_local_names, 5);
    check_timed(test, literal("beta"), beta_local_names, 1);
    check_timed(test, literal("gamma"), all_local_names, 0);
}

// ---- Generator ------------------------------------------------------------

// splitmix64 as splitmix64.c writes it, transcribed again here.
[[nodiscard]] u64 reference_splitmix64(u64& x) {
    x += 0x9e3779b97f4a7c15;
    u64 z = x;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
    z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
    u64 result = z ^ (z >> 31);
    return result;
}

// The published outputs of splitmix64.c could not be copied from this seat
// (no network access by rule), so the first output for seed 0 is derived by
// hand, every product reduced mod 2^64 by 32-bit halves and 16-bit limbs:
//   z = 0 + 0x9e3779b97f4a7c15         = 0x9e3779b97f4a7c15
//   z ^ (z >> 30)                       = 0x9e3779bb07979af0
//   * 0xbf58476d1ce4e5b9                = 0x6f68261b57e7a770
//   z ^ (z >> 27)                       = 0x6f682616bae3641a
//   * 0x94d049bb133111eb                = 0xe220a838bf5c9dde
//   z ^ (z >> 31)                       = 0xe220a8397b1dcdaf
// The other three state words are checked against the transcription above.
void test_generator_seed(Test& test) {
    Generator generator = generator_from_seed(0);
    MIR_CHECK(test, generator.state[0] == 0xe220a8397b1dcdaf);
    u64 x = 0;
    for (usize index = 0; index != 4; ++index) {
        MIR_CHECK(test, generator.state[index] == reference_splitmix64(x));
    }
    Generator other = generator_from_seed(1);
    MIR_CHECK(test, other.state[0] != generator.state[0]);
}

// xoshiro256** from the state {1, 2, 3, 4}, set directly as
// xoshiro256starstar.c allows, traced by hand (its published outputs could
// not be copied from this seat):
//   1: result = rotl(2 * 5, 7) * 9 = 1280 * 9 = 0x2d00; t = 2 << 17 = 0x40000;
//      s2 = 3 ^ 1 = 2, s3 = 4 ^ 2 = 6, s1 = 2 ^ 2 = 0, s0 = 1 ^ 6 = 7,
//      s2 = 2 ^ 0x40000 = 0x40002, s3 = rotl(6, 45) = 0xc00000000000.
//   2: result = rotl(0, 7) * 9 = 0; t = 0; s2 = 0x40005, s1 = 0x40005,
//      s0 = 0xc00000000007, s3 = rotl(0xc00000000000, 45) = 0x18000000.
//   3: result = rotl(0x140019, 7) * 9 = 0xa000c80 * 9 = 0x5a007080;
//      s1 = 0x40005 ^ 0xc00000040002 = 0xc00000000007.
//   4: result = rotl(0x3c00000000023, 7) * 9 = 0x1e0000000001180 * 9
//      = 0x10e0000000009d80.
void test_generator_steps(Test& test) {
    Generator generator = {{1, 2, 3, 4}};
    MIR_CHECK(test, generator.next() == 0x2d00);
    MIR_CHECK(test, generator.state[0] == 7 && generator.state[1] == 0);
    MIR_CHECK(test, generator.state[2] == 0x40002 && generator.state[3] == 0xc00000000000);
    MIR_CHECK(test, generator.next() == 0);
    MIR_CHECK(test, generator.next() == 0x5a007080);
    MIR_CHECK(test, generator.next() == 0x10e0000000009d80);
}

// `below` stays in range for 1, 2, 3, 2^63 + 1 (rejecting about half the
// draws) and 2^64 - 1, reaches the upper half of 2^63 + 1, and for bound 3
// gives each value 333333 +- 3000 times in 10^6 draws: each count is
// binomial(10^6, 1/3), standard deviation about 471, so the tolerance is
// about 6.4 deviations (the seed is fixed, so the outcome is too).
void test_generator_below(Test& test) {
    Generator generator = generator_from_seed(0x7e57000000000011);
    const u64 bounds[5] = {1, 2, 3, (static_cast<u64>(1) << 63) + 1, ~static_cast<u64>(0)};
    bool in_range = true;
    bool upper_half = false;
    for (usize bound_index = 0; bound_index != 5; ++bound_index) {
        u64 bound = bounds[bound_index];
        for (usize draw = 0; draw != 10000; ++draw) {
            u64 value = generator.below(bound);
            in_range = in_range && value < bound;
            if (bound_index == 3 && value >= (static_cast<u64>(1) << 63)) {
                upper_half = true;
            }
        }
    }
    MIR_CHECK(test, in_range);
    MIR_CHECK(test, upper_half);
    u64 counts[3] = {0, 0, 0};
    for (usize draw = 0; draw != 1000000; ++draw) {
        u64 value = generator.below(3);
        counts[value] += 1;
    }
    for (usize index = 0; index != 3; ++index) {
        MIR_CHECK(test, counts[index] >= 330333 && counts[index] <= 336333);
    }
}

constexpr usize boundary_capacity = 2 * (9 + 3 * 64);

// The boundary set the piece lists for `width` under `interpret`, written
// plainly and without duplicates: 0, 1, 2, the maximum and minimum and their
// neighbours, 2^k and 2^k +- 1 for every k < width, and for signed every
// one of those negated, all as `width`-bit patterns.
[[nodiscard]] usize boundary_set(u32 width, Interpretation interpret, u64* values) {
    u64 mask = ~static_cast<u64>(0);
    if (width != 64) {
        mask = (static_cast<u64>(1) << width) - 1;
    }
    u64 maximum_value = mask;
    u64 minimum_value = 0;
    if (interpret == Interpretation::as_signed) {
        maximum_value = mask >> 1;
        minimum_value = maximum_value + 1;
    }
    u64 listed[boundary_capacity] = {};
    usize count = 0;
    listed[count++] = 0;
    listed[count++] = 1;
    listed[count++] = 2;
    listed[count++] = maximum_value;
    listed[count++] = maximum_value - 1;
    listed[count++] = maximum_value + 1;
    listed[count++] = minimum_value;
    listed[count++] = minimum_value + 1;
    listed[count++] = minimum_value - 1;
    for (u32 k = 0; k != width; ++k) {
        u64 power = static_cast<u64>(1) << k;
        listed[count++] = power;
        listed[count++] = power - 1;
        listed[count++] = power + 1;
    }
    if (interpret == Interpretation::as_signed) {
        usize positive = count;
        for (usize index = 0; index != positive; ++index) {
            listed[count++] = 0 - listed[index];
        }
    }
    usize unique = 0;
    for (usize index = 0; index != count; ++index) {
        u64 value = listed[index] & mask;
        bool repeated = false;
        for (usize earlier = 0; earlier != unique; ++earlier) {
            repeated = repeated || values[earlier] == value;
        }
        if (!repeated) {
            values[unique++] = value;
        }
    }
    return unique;
}

// Every listed boundary value of widths 1, 8, 32 and 64, unsigned and
// signed, appears within 10^5 draws, and every draw fits its width.
void test_generator_boundary(Test& test) {
    Generator generator = generator_from_seed(0x7e57000000000012);
    const u32 widths[4] = {1, 8, 32, 64};
    const Interpretation interpretations[2] = {Interpretation::as_unsigned, Interpretation::as_signed};
    for (usize width_index = 0; width_index != 4; ++width_index) {
        u32 width = widths[width_index];
        u64 mask = ~static_cast<u64>(0);
        if (width != 64) {
            mask = (static_cast<u64>(1) << width) - 1;
        }
        for (usize interpretation_index = 0; interpretation_index != 2; ++interpretation_index) {
            Interpretation interpret = interpretations[interpretation_index];
            u64 values[boundary_capacity] = {};
            usize count = boundary_set(width, interpret, values);
            bool seen[boundary_capacity] = {};
            bool fits = true;
            for (usize draw = 0; draw != 100000; ++draw) {
                u64 value = generator.boundary(width, interpret);
                fits = fits && (value & ~mask) == 0;
                for (usize index = 0; index != count; ++index) {
                    if (values[index] == value) {
                        seen[index] = true;
                        break;
                    }
                }
            }
            bool all_seen = true;
            for (usize index = 0; index != count; ++index) {
                all_seen = all_seen && seen[index];
            }
            MIR_CHECK(test, fits);
            MIR_CHECK(test, all_seen);
        }
    }
}

struct FloatFormat {
    u32 exponent_bits;
    u32 significand_bits;
    bool explicit_integer_bit;
};

// What a plain decoder reads a pattern as. `invalid` is an explicit integer
// bit that disagrees with the exponent (x87's unnormals and pseudo forms).
enum class FloatKind : u8 {
    zero,
    smallest_subnormal,
    largest_subnormal,
    other_subnormal,
    smallest_normal,
    largest_finite,
    one,
    above_power_of_two,
    below_power_of_two,
    other_normal,
    infinity,
    quiet_nan,
    signaling_nan,
    invalid,
};

constexpr usize float_kinds = 14;

[[nodiscard]] u128 low_ones_128(u32 count) {
    u128 ones = (static_cast<u128>(1) << count) - 1;
    return ones;
}

// Decodes `bits` under `format` into its kind and sign.
[[nodiscard]] FloatKind classify(u128 bits, const FloatFormat& format, u32& sign) {
    u32 integer_bits = 0;
    if (format.explicit_integer_bit) {
        integer_bits = 1;
    }
    u32 fraction_bits = format.significand_bits - integer_bits;
    u32 total_bits = 1 + format.exponent_bits + format.significand_bits;
    u64 exponent_all_ones = (static_cast<u64>(1) << format.exponent_bits) - 1;
    u64 bias = (static_cast<u64>(1) << (format.exponent_bits - 1)) - 1;
    u128 fraction_all_ones = low_ones_128(fraction_bits);
    sign = static_cast<u32>((bits >> (total_bits - 1)) & 1);
    u64 exponent = static_cast<u64>((bits >> format.significand_bits) & exponent_all_ones);
    u128 fraction = bits & fraction_all_ones;
    if (format.explicit_integer_bit) {
        u64 integer = static_cast<u64>((bits >> fraction_bits) & 1);
        u64 expected = 0;
        if (exponent != 0) {
            expected = 1;
        }
        if (integer != expected) {
            return FloatKind::invalid;
        }
    }
    if (exponent == 0) {
        if (fraction == 0) {
            return FloatKind::zero;
        }
        if (fraction == 1) {
            return FloatKind::smallest_subnormal;
        }
        if (fraction == fraction_all_ones) {
            return FloatKind::largest_subnormal;
        }
        return FloatKind::other_subnormal;
    }
    if (exponent == exponent_all_ones) {
        if (fraction == 0) {
            return FloatKind::infinity;
        }
        u128 quiet = static_cast<u128>(1) << (fraction_bits - 1);
        if ((fraction & quiet) != 0) {
            return FloatKind::quiet_nan;
        }
        return FloatKind::signaling_nan;
    }
    if (exponent == 1 && fraction == 0) {
        return FloatKind::smallest_normal;
    }
    if (exponent == exponent_all_ones - 1 && fraction == fraction_all_ones) {
        return FloatKind::largest_finite;
    }
    if (exponent == bias && fraction == 0) {
        return FloatKind::one;
    }
    if (fraction == 1) {
        return FloatKind::above_power_of_two;
    }
    if (fraction == fraction_all_ones) {
        return FloatKind::below_power_of_two;
    }
    return FloatKind::other_normal;
}

// Every class, with both signs, for binary16, binary32, binary64,
// binary128 and x87 within 20000 draws each (each signed class has
// probability at least 3/4 * 1/11 * 1/2 * 1/2 per draw), and nothing above
// the format's width.
void test_generator_float_bits(Test& test) {
    Generator generator = generator_from_seed(0x7e57000000000013);
    const FloatFormat formats[5] = {
        {5, 10, false},
        {8, 23, false},
        {11, 52, false},
        {15, 112, false},
        {15, 64, true},
    };
    const FloatKind required[12] = {
        FloatKind::zero, FloatKind::smallest_subnormal, FloatKind::largest_subnormal, FloatKind::other_subnormal,
        FloatKind::smallest_normal, FloatKind::largest_finite, FloatKind::one, FloatKind::above_power_of_two,
        FloatKind::below_power_of_two, FloatKind::infinity, FloatKind::quiet_nan, FloatKind::signaling_nan,
    };
    for (usize format_index = 0; format_index != 5; ++format_index) {
        const FloatFormat& format = formats[format_index];
        u32 total_bits = 1 + format.exponent_bits + format.significand_bits;
        bool seen[float_kinds][2] = {};
        bool fits = true;
        for (usize draw = 0; draw != 20000; ++draw) {
            u128 bits = generator.float_bits(format.exponent_bits, format.significand_bits, format.explicit_integer_bit);
            if (total_bits < 128) {
                fits = fits && (bits >> total_bits) == 0;
            }
            u32 sign = 0;
            FloatKind kind = classify(bits, format, sign);
            seen[static_cast<usize>(kind)][sign] = true;
        }
        bool all_seen = true;
        for (usize index = 0; index != 12; ++index) {
            usize kind = static_cast<usize>(required[index]);
            all_seen = all_seen && seen[kind][0] && seen[kind][1];
        }
        MIR_CHECK(test, fits);
        MIR_CHECK(test, all_seen);
    }
}

// ---- Golden files ---------------------------------------------------------

// Runs check_golden_at on a Test of its own whose notes go to a capture, and
// checks its failure count and its notes byte for byte.
void expect_golden(Test& test, Bytes data, Bytes regenerate, Bytes name, Bytes actual, u32 expected_failures, Bytes expected_notes) {
    Capture capture = {};
    Test inner = {};
    inner.name = literal("inner");
    inner.sink = TestSink{capture_write, &capture};
    check_golden_at(inner, data, regenerate, name, actual, Site{"golden.cpp", 1});
    Bytes notes = {capture.bytes, capture.count};
    MIR_CHECK(test, inner.failures == expected_failures);
    MIR_CHECK(test, !capture.overflowed);
    MIR_CHECK(test, equal(notes, expected_notes));
}

// A golden file written by regeneration into MIR_TEST_TMP compares equal;
// a changed byte and changed lengths fail with the expected notes; a second
// regeneration replaces the file; bad names, a missing file, an unset data
// directory and an oversize file fail.
void test_golden(Test& test) {
    u8 directory_storage[os::path_limit] = {};
    MutableBytes into = {directory_storage, sizeof(directory_storage)};
    Result<usize> temporary = os::environment(literal("MIR_TEST_TMP"), into);
    bool available = temporary.status == Status::ok && temporary.value != 0;
    MIR_CHECK(test, available);
    if (!available) {
        note(test, literal("MIR_TEST_TMP is not set"));
        return;
    }
    Bytes directory = {directory_storage, temporary.value};
    Bytes none = {nullptr, 0};
    Bytes contents = literal("golden contents 0123");

    expect_golden(test, none, directory, literal("sample/one.txt"), contents, 0, literal("  note regenerated sample/one.txt\n"));
    expect_golden(test, directory, none, literal("sample/one.txt"), contents, 0, literal(""));

    u8 changed_storage[20] = {};
    MutableBytes changed = {changed_storage, sizeof(changed_storage)};
    copy(changed, contents);
    changed[5] = static_cast<u8>(changed[5] ^ 0x01);
    expect_golden(test, directory, none, literal("sample/one.txt"), changed, 1,
                  literal("  note golden sample/one.txt: first difference at byte 5, golden 20 bytes, actual 20 bytes\n"));
    expect_golden(test, directory, none, literal("sample/one.txt"), literal("golden contents 01234"), 1,
                  literal("  note golden sample/one.txt: first difference at byte 20, golden 20 bytes, actual 21 bytes\n"));
    expect_golden(test, directory, none, literal("sample/one.txt"), literal("golden contents 012"), 1,
                  literal("  note golden sample/one.txt: first difference at byte 19, golden 20 bytes, actual 19 bytes\n"));

    expect_golden(test, none, directory, literal("sample/one.txt"), changed, 0, literal("  note regenerated sample/one.txt\n"));
    expect_golden(test, directory, none, literal("sample/one.txt"), changed, 0, literal(""));
    expect_golden(test, directory, none, literal("sample/one.txt"), contents, 1,
                  literal("  note golden sample/one.txt: first difference at byte 5, golden 20 bytes, actual 20 bytes\n"));

    expect_golden(test, directory, directory, literal("sample/../one.txt"), contents, 1, literal("  note golden sample/../one.txt: invalid name\n"));
    expect_golden(test, directory, none, literal("../one.txt"), contents, 1, literal("  note golden ../one.txt: invalid name\n"));
    expect_golden(test, directory, none, literal("sample/.."), contents, 1, literal("  note golden sample/..: invalid name\n"));
    expect_golden(test, directory, none, literal("/one.txt"), contents, 1, literal("  note golden /one.txt: invalid name\n"));
    expect_golden(test, directory, none, literal("sample//one.txt"), contents, 1, literal("  note golden sample//one.txt: invalid name\n"));
    expect_golden(test, directory, none, literal("bad name"), contents, 1, literal("  note golden bad name: invalid name\n"));
    expect_golden(test, directory, none, literal(""), contents, 1, literal("  note golden : invalid name\n"));

    expect_golden(test, directory, none, literal("absent.txt"), contents, 1, literal("  note golden absent.txt: missing\n"));
    expect_golden(test, none, none, literal("sample/one.txt"), contents, 1, literal("  note golden sample/one.txt: MIR_TEST_DATA is not set\n"));

    // One byte past golden_limit, written sparsely at that offset.
    u8 path_storage[os::path_limit] = {};
    Bytes suffix = literal("/golden/big.bin");
    if (directory.count + suffix.count >= os::path_limit) {
        MIR_CHECK(test, false);
        return;
    }
    MutableBytes path_head = {path_storage, directory.count};
    MutableBytes path_tail = {path_storage + directory.count, suffix.count};
    copy(path_head, directory);
    copy(path_tail, suffix);
    Bytes big_path = {path_storage, directory.count + suffix.count};
    Status stale = os::remove(big_path);
    static_cast<void>(stale);  // absent in a fresh MIR_TEST_TMP
    Result<os::File> opened = os::open(big_path, os::OpenMode::create_new);
    MIR_CHECK(test, opened.status == Status::ok);
    if (opened.status == Status::ok) {
        os::File big = opened.value;
        u8 last_storage[1] = {0x5a};
        Bytes last = {last_storage, 1};
        Status written = os::write_at(big, golden_limit, last);
        Status closed = os::close(big);
        MIR_CHECK(test, written == Status::ok && closed == Status::ok);
        expect_golden(test, directory, none, literal("big.bin"), contents, 1,
                      literal("  note golden big.bin: 67108865 bytes, above the limit of 67108864\n"));
        Status removed = os::remove(big_path);
        MIR_CHECK(test, removed == Status::ok);
    }

    // The environment-reading entry refuses a bad name before reading anything.
    Capture capture = {};
    Test inner = {};
    inner.sink = TestSink{capture_write, &capture};
    check_golden(inner, literal("../x"), contents, Site{"golden.cpp", 2});
    Bytes notes = {capture.bytes, capture.count};
    MIR_CHECK(test, inner.failures == 1);
    MIR_CHECK(test, equal(notes, literal("  note golden ../x: invalid name\n")));
}

const TestCase test_cases[] = {
    {"test_check_counts", test_check_counts},
    {"test_check_cap_exact", test_check_cap_exact},
    {"test_run_filtered", test_run_filtered},
    {"test_run_all", test_run_all},
    {"test_notes", test_notes},
    {"test_run_timed", test_run_timed},
    {"test_generator_seed", test_generator_seed},
    {"test_generator_steps", test_generator_steps},
    {"test_generator_below", test_generator_below},
    {"test_generator_boundary", test_generator_boundary},
    {"test_generator_float_bits", test_generator_float_bits},
    {"test_golden", test_golden},
};

} // namespace

extern const Span<const TestCase> test_tests = {test_cases, sizeof(test_cases) / sizeof(test_cases[0])};

} // namespace mir::core
