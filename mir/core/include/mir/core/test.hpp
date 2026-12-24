#pragma once

// MIR.Core module 11, `test`: explicit test tables and their runner. This is
// the skeleton every module's tests are written against from the start; the
// golden comparison and the fixed-seed generator join it later and include
// the lower modules they need. Nothing registers itself at start-up: each
// test source defines one constant table and tests/all.cpp lists the tables'
// addresses.

#include "mir/core/base.hpp"

namespace mir::core {

// Failures beyond this many in one test are counted but not recorded.
inline constexpr u32 test_failure_sites = 16;

// The context of one running test, owned by the runner for its duration.
struct Test {
    Bytes name;
    u32 checks;
    u32 failures;
    Site failure_sites[test_failure_sites];
};

using TestFunction = void (*)(Test& test);

struct TestCase {
    const char* name;
    TestFunction function;
};

// Records one check; on failure records `site` and continues.
void check(Test& test, bool condition, Site site);

#define MIR_CHECK(test, condition) ::mir::core::check((test), (condition), MIR_SITE)

// Where the runner writes its report: write(context, bytes) for every piece
// of output, in order. The tool wires it to os::write_out.
struct TestSink {
    void (*write)(void* context, Bytes bytes);
    void* context;
};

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

} // namespace mir::core
