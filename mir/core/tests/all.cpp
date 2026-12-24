// The test program of MIR.Core: every module's table, listed by address, and
// the program's entry. Nothing registers itself; a module's tests run only
// when its table is listed here. The first argument, if any, filters tests by
// name.

#include "mir/core/os.hpp"
#include "mir/core/test.hpp"

namespace mir::core {

extern const Span<const TestCase> base_tests;
extern const Span<const TestCase> os_tests;
extern const Span<const TestCase> memory_tests;
extern const Span<const TestCase> containers_tests;
extern const Span<const TestCase> text_tests;
extern const Span<const TestCase> simd_tests;
extern const Span<const TestCase> hash_tests;
extern const Span<const TestCase> number_tests;
extern const Span<const TestCase> thread_tests;
extern const Span<const TestCase> cli_tests;
extern const Span<const TestCase> test_tests;

// The os tests start this program as a child; os_test_entry runs the child's
// behaviour and returns true when the arguments ask for one.
bool os_test_entry(Span<Bytes> arguments, int& exit_code);

namespace {

const Span<const TestCase>* const all_tables[] = {
    &base_tests,
    &os_tests,
    &memory_tests,
    &containers_tests,
    &text_tests,
    &simd_tests,
    &hash_tests,
    &number_tests,
    &thread_tests,
    &cli_tests,
    &test_tests,
};

void write_to_standard_output(void* context, Bytes bytes) {
    (void)context;
    Status written = os::write_out(bytes);
    if (written != Status::ok) {
        trap(Fault::system, MIR_SITE);
    }
}

} // namespace

int run_all(Span<Bytes> arguments) {
    int child_exit_code = 0;
    if (os_test_entry(arguments, child_exit_code)) {
        return child_exit_code;
    }
    Bytes filter = {nullptr, 0};
    if (arguments.count > 1) {
        filter = arguments[1];
    }
    Span<const TestTable* const> tables = {all_tables, sizeof(all_tables) / sizeof(all_tables[0])};
    TestSink sink = {write_to_standard_output, nullptr};
    u32 failed = run_tests(tables, filter, sink);
    int code = 0;
    if (failed != 0) {
        code = 1;
    }
    return code;
}

} // namespace mir::core

int mir_main(mir::core::Span<mir::core::Bytes> arguments) {
    int code = mir::core::run_all(arguments);
    return code;
}
