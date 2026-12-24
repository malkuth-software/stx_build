// MIR.Core module 11, `test`, skeleton: `check` and the table runner of
// test.hpp. Decimal formatting is a local routine here because `text` (3)
// lies between `base` and `test` and the skeleton does not wait for it; the
// full `test` replaces the routine with `text`'s.

#include "mir/core/test.hpp"

namespace mir::core {

void check(Test& test, bool condition, Site site) {
    test.checks += 1;
    if (condition) {
        return;
    }
    test.failures += 1;
    if (test.failures <= test_failure_sites) {
        test.failure_sites[test.failures - 1] = site;
    }
}

namespace {

// The bytes of a terminated string with static storage (a case name or a
// site's file), without the terminator; a null pointer gives no bytes.
[[nodiscard]] Bytes terminated_bytes(const char* text) {
    Bytes bytes = {nullptr, 0};
    if (text == nullptr) {
        return bytes;
    }
    usize count = 0;
    while (text[count] != 0) {
        count += 1;
    }
    bytes.data = reinterpret_cast<const u8*>(text);
    bytes.count = count;
    return bytes;
}

// True when `pattern` occurs in `text` as a contiguous run of bytes; the empty
// pattern occurs in every text.
[[nodiscard]] bool contains(Bytes text, Bytes pattern) {
    if (pattern.count == 0) {
        return true;
    }
    if (pattern.count > text.count) {
        return false;
    }
    usize last_start = text.count - pattern.count;
    for (usize start = 0; start <= last_start; start += 1) {
        Bytes window = {text.data + start, pattern.count};
        if (equal(window, pattern)) {
            return true;
        }
    }
    return false;
}

void write_bytes(TestSink sink, Bytes bytes) {
    sink.write(sink.context, bytes);
}

// The shortest decimal form of `value`; a u32 has at most 10 digits. The
// digits are formed least significant first at the end of a local buffer and
// written before the buffer ends.
void write_decimal(TestSink sink, u32 value) {
    u8 digits[10] = {};
    usize start = sizeof(digits);
    u32 rest = value;
    do {
        start -= 1;
        u32 digit = rest % 10;
        digits[start] = static_cast<u8>('0' + digit);
        rest /= 10;
    } while (rest != 0);
    Bytes text = {digits + start, sizeof(digits) - start};
    write_bytes(sink, text);
}

// "  at <file>:<line>\n" for each recorded site, then "  and <n> more\n" when
// more checks failed than were recorded.
void write_failure_sites(TestSink sink, const Test& test) {
    u32 recorded = minimum(test.failures, test_failure_sites);
    for (u32 index = 0; index < recorded; index += 1) {
        const Site& site = test.failure_sites[index];
        write_bytes(sink, literal("  at "));
        write_bytes(sink, terminated_bytes(site.file));
        write_bytes(sink, literal(":"));
        write_decimal(sink, site.line);
        write_bytes(sink, literal("\n"));
    }
    if (test.failures > test_failure_sites) {
        write_bytes(sink, literal("  and "));
        write_decimal(sink, test.failures - test_failure_sites);
        write_bytes(sink, literal(" more\n"));
    }
}

} // namespace

u32 run_tests(Span<const TestTable* const> tables, Bytes filter, TestSink sink) {
    u32 passed = 0;
    u32 failed = 0;
    for (usize table_index = 0; table_index < tables.count; table_index += 1) {
        const TestTable& table = *tables[table_index];
        for (usize case_index = 0; case_index < table.count; case_index += 1) {
            const TestCase& test_case = table[case_index];
            Bytes name = terminated_bytes(test_case.name);
            if (!contains(name, filter)) {
                continue;
            }
            require(test_case.function != nullptr, MIR_SITE);
            Test test = {};
            test.name = name;
            test_case.function(test);
            if (test.failures == 0) {
                passed += 1;
                write_bytes(sink, literal("ok "));
                write_bytes(sink, name);
                write_bytes(sink, literal("\n"));
                continue;
            }
            failed += 1;
            write_bytes(sink, literal("FAIL "));
            write_bytes(sink, name);
            write_bytes(sink, literal("\n"));
            write_failure_sites(sink, test);
        }
    }
    write_decimal(sink, passed);
    write_bytes(sink, literal(" passed, "));
    write_decimal(sink, failed);
    write_bytes(sink, literal(" failed\n"));
    return failed;
}

} // namespace mir::core
