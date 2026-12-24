#pragma once

// MIR.Core module 11, `test`: explicit test tables and their runner, notes
// and timing (src/test.cpp), the fixed-seed generator (src/test_generator.cpp)
// and the golden-file comparison (src/test_golden.cpp). Nothing registers
// itself at start-up: each test source defines one constant table and
// tests/all.cpp lists the tables' addresses.

#include "mir/core/base.hpp"

namespace mir::core {

// Failures beyond this many in one test are counted but not recorded.
inline constexpr u32 test_failure_sites = 16;

// Where the runner writes its report: write(context, bytes) for every piece
// of output, in order. The tool wires it to os::write_out.
struct TestSink {
    void (*write)(void* context, Bytes bytes);
    void* context;
};

// The context of one running test, owned by the runner for its duration.
struct Test {
    Bytes name;
    u32 checks;
    u32 failures;
    Site failure_sites[test_failure_sites];
    // The runner's sink, so a test can write a note. The runner fills it;
    // a Test built elsewhere with a null `write` takes notes silently.
    TestSink sink;
};

using TestFunction = void (*)(Test& test);

struct TestCase {
    const char* name;
    TestFunction function;
};

// Records one check; on failure records `site` and continues.
void check(Test& test, bool condition, Site site);

#define MIR_CHECK(test, condition) ::mir::core::check((test), (condition), MIR_SITE)

// One table per test source:
//
//     const TestCase base_cases[] = {{"add_overflow", test_add_overflow}, ...};
//     extern const Span<const TestCase> base_tests = {base_cases, sizeof(base_cases) / sizeof(base_cases[0])};
//
// and in tests/all.cpp, by address (constant initialization across
// translation units needs addresses, not values):
//
//     const Span<const TestCase>* const all_tables[] = {&base_tests, ...};
using TestTable = Span<const TestCase>;

// Runs every test whose name contains `filter` (all when empty), in table
// order then case order, and writes through `sink`: "ok <name>\n" for a
// passing test; for a failing one "FAIL <name>\n", then "  at <file>:<line>\n"
// per recorded site and "  and <n> more\n" when more failed than were
// recorded; after all, "<passed> passed, <failed> failed\n". Returns the
// number of failed tests. Output is a pure function of the tables and the
// filter.
[[nodiscard]] u32 run_tests(Span<const TestTable* const> tables, Bytes filter, TestSink sink);

// ---- Notes and timing ------------------------------------------------------

// Writes "  note <bytes>\n" through the runner's sink, in order with the test's report line.
// Notes are written as the test runs, so a test's notes precede its "ok" or
// "FAIL" line. Nothing is written when test.sink.write is null.
void note(Test& test, Bytes text);

// As run_tests, and when `timing.write` is not null, writes "<milliseconds> <name>\n" through `timing`
// after each test, measured with os::monotonic_ns (the timing sink is never the deterministic report).
// The milliseconds are whole, rounded down. With a null `timing.write` the
// clock is not read. The report through `sink` is byte for byte run_tests's.
[[nodiscard]] u32 run_tests_timed(Span<const TestTable* const> tables, Bytes filter, TestSink sink, TestSink timing);

// ---- The fixed-seed generator ----------------------------------------------

// How `Generator::boundary` reads a width's bit patterns.
enum class Interpretation : u8 { as_unsigned, as_signed };

// xoshiro256** (Blackman and Vigna, 2018), state expanded from one 64-bit seed by splitmix64.
// A plain record owned by its test; the same seed gives the same sequence on
// every host.
struct Generator {
    u64 state[4];
    [[nodiscard]] u64 next();
    // Uniform in [0, bound) without bias (Lemire's multiply-and-reject on u128); bound > 0.
    // A zero bound traps (Fault::invariant).
    [[nodiscard]] u64 below(u64 bound);
    // Fills `bytes`: eight bytes per draw, little-endian, the last draw cut
    // to what remains.
    void fill(MutableBytes bytes);
    // A value of `width` bits (1..64), drawn with probability 1/2 from the boundary set of that width
    // read under `interpret` (0, 1, 2, the maximum and minimum and their neighbours, 2^k and 2^k ± 1 for
    // every k < width, and their negations for signed), else uniform; returned zero-extended.
    // A width outside 1..64 traps (Fault::invariant).
    [[nodiscard]] u64 boundary(u32 width, Interpretation interpret);
    // An IEEE-style bit pattern with `exponent_bits` and `significand_bits` (the stored fraction; for
    // the x87 format pass explicit_integer_bit = true and 64), weighted: with probability 3/4 one of the
    // special classes chosen uniformly — ±0, ±smallest subnormal, ±largest subnormal, ±smallest normal,
    // ±largest finite, ±1, ±infinity, quiet and signaling NaNs with random payloads, a value one unit
    // either side of a power of two, a random subnormal — else a uniformly random pattern.
    // The pattern occupies the low 1 + exponent_bits + significand_bits bits
    // (sign highest), the rest zero; the sign of every class is random.
    // Requires 2 <= exponent_bits <= 30, a stored fraction of at least 2 bits
    // and a total of at most 128 bits (trap otherwise).
    [[nodiscard]] u128 float_bits(u32 exponent_bits, u32 significand_bits, bool explicit_integer_bit);
};
[[nodiscard]] Generator generator_from_seed(u64 seed);

// ---- Golden files ----------------------------------------------------------

// Compares `actual` with the golden file `golden/<name>` under the directory named by MIR_TEST_DATA.
// When MIR_TEST_REGENERATE names a directory, writes `actual` to `<that directory>/golden/<name>`
// instead (by a sibling file and rename), records a note "regenerated <name>", and passes. A missing
// golden file, an unset MIR_TEST_DATA, a read error, or a difference is a recorded failure at `site`
// with a note giving the first differing byte offset and both lengths. Golden files are at most
// golden_limit bytes; a larger one is a failure, checked before reading. `name` is a relative path of
// bytes [A-Za-z0-9._-/] with no ".." segment (failure otherwise). Reading uses one arena per call,
// created and destroyed inside the call.
//
// Every failure records one failed check at `site` and one note beginning
// "golden <name>: " that says what failed; a difference's note is
// "golden <name>: first difference at byte <offset>, golden <n> bytes,
// actual <m> bytes". An empty or unset MIR_TEST_REGENERATE means compare. A
// name with an empty segment (a leading, trailing or doubled '/') is refused
// too.
inline constexpr u64 golden_limit = 64ull * 1024 * 1024;
void check_golden(Test& test, Bytes name, Bytes actual, Site site);
#define MIR_CHECK_GOLDEN(test, name, actual) ::mir::core::check_golden((test), (name), (actual), MIR_SITE)

// check_golden with the data and regeneration directories given rather than
// read from the environment (an empty `regenerate_directory` means compare):
// the form check_golden calls, and the one a test of golden files itself uses.
void check_golden_at(Test& test, Bytes data_directory, Bytes regenerate_directory, Bytes name, Bytes actual, Site site);

} // namespace mir::core
