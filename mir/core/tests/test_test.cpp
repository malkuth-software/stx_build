// Tests of the MIR.Core `test` skeleton: `check` counting and its recording
// cap, and the exact bytes `run_tests` writes. The deliberately failing cases
// live only in local tables run through a local sink; they never reach the
// program's own tables.

#include "mir/core/test.hpp"

namespace mir::core {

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

const TestCase test_cases[] = {
    {"test_check_counts", test_check_counts},
    {"test_check_cap_exact", test_check_cap_exact},
    {"test_run_filtered", test_run_filtered},
    {"test_run_all", test_run_all},
};

} // namespace

extern const Span<const TestCase> test_tests = {test_cases, sizeof(test_cases) / sizeof(test_cases[0])};

} // namespace mir::core
