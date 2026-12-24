// Tests of MIR.Core module 10, `cli`. Scanning: every option form for flags,
// required and attached options, clusters (one ending in a valued option),
// "--" and "-", unknown options with the scanner continuing, missing values
// at the end. Splitting: both quotings against hand-derived expectations, the
// Microsoft documentation's examples among them, unterminated quotes, empty
// quoted arguments and every whitespace byte. Expansion: nesting exactly to
// the depth bound and one beyond, a self-including file, a missing file kept
// literally, the argument and size bounds, with every file under the
// directory named by MIR_TEST_TMP.

#include "mir/core/cli.hpp"
#include "mir/core/os.hpp"
#include "mir/core/test.hpp"
#include "mir/core/text.hpp"

namespace mir::core {

namespace {

[[nodiscard]] Bytes c_text(const char* text) {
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

// ---- Scanning --------------------------------------------------------------------

constexpr u32 id_verbose = 1;
constexpr u32 id_output = 2;
constexpr u32 id_include = 3;
constexpr u32 id_define = 4;
constexpr u32 id_target = 5;
constexpr u32 id_x = 6;
constexpr u32 id_quiet = 7;

struct SpecTable {
    OptionSpec specs[7];
};

[[nodiscard]] SpecTable spec_table() {
    SpecTable table = {{
        {literal("verbose"), 'v', OptionValue::none, id_verbose},
        {literal("output"), 'o', OptionValue::required, id_output},
        {literal("include"), 'I', OptionValue::attached, id_include},
        {literal("define"), 'D', OptionValue::attached, id_define},
        {literal("target"), 0, OptionValue::required, id_target},
        {literal(""), 'x', OptionValue::none, id_x},
        {literal("quiet"), 0, OptionValue::none, id_quiet},
    }};
    return table;
}

// One expected result of Scanner::next; a null value is the empty value.
struct Expected {
    Status status;
    ScanKind kind;
    u32 option_id;
    const char* value;
};

void check_scan(Test& test, Span<const Bytes> arguments, Span<const Expected> expected) {
    SpecTable table = spec_table();
    Span<const OptionSpec> specs = {table.specs, 7};
    Scanner scanner = scanner_over(arguments, specs);
    for (usize index = 0; index < expected.count; index += 1) {
        const Expected& want = expected[index];
        Result<Scanned> got = scanner.next();
        bool same = got.status == want.status && got.value.kind == want.kind;
        if (want.kind == ScanKind::option) {
            same = same && got.value.option_id == want.option_id;
        }
        same = same && equal(got.value.value, c_text(want.value));
        MIR_CHECK(test, same);
    }
    // At the end, and every time after.
    for (u32 repeat = 0; repeat < 2; repeat += 1) {
        Result<Scanned> end = scanner.next();
        MIR_CHECK(test, end.status == Status::missing && end.value.kind == ScanKind::end);
    }
}

void test_scan_flags(Test& test) {
    const Bytes arguments[] = {literal("--verbose"), literal("-v"), literal("--quiet"), literal("-x"), literal("")};
    const Expected expected[] = {
        {Status::ok, ScanKind::option, id_verbose, nullptr},
        {Status::ok, ScanKind::option, id_verbose, nullptr},
        {Status::ok, ScanKind::option, id_quiet, nullptr},
        {Status::ok, ScanKind::option, id_x, nullptr},
        {Status::ok, ScanKind::positional, 0, nullptr},
    };
    check_scan(test, Span<const Bytes>{arguments, 5}, Span<const Expected>{expected, 5});
}

void test_scan_required(Test& test) {
    const Bytes arguments[] = {
        literal("--output=a.o"), literal("--output"), literal("b.o"), literal("--output="),
        literal("--target=x86_64-linux"), literal("--target"), literal("-v"),
        literal("-oout"), literal("-o"), literal("out2"), literal("-o"), literal("--"),
    };
    const Expected expected[] = {
        {Status::ok, ScanKind::option, id_output, "a.o"},
        {Status::ok, ScanKind::option, id_output, "b.o"},
        {Status::ok, ScanKind::option, id_output, nullptr},
        {Status::ok, ScanKind::option, id_target, "x86_64-linux"},
        // A required value is the next argument whatever it looks like.
        {Status::ok, ScanKind::option, id_target, "-v"},
        {Status::ok, ScanKind::option, id_output, "out"},
        {Status::ok, ScanKind::option, id_output, "out2"},
        {Status::ok, ScanKind::option, id_output, "--"},
    };
    check_scan(test, Span<const Bytes>{arguments, 12}, Span<const Expected>{expected, 8});
}

void test_scan_attached(Test& test) {
    const Bytes arguments[] = {
        literal("-Ipath"), literal("-DX=1"), literal("--include=dir"), literal("--define="),
        literal("-I"), literal("next"), literal("--include"), literal("after"),
    };
    const Expected expected[] = {
        {Status::ok, ScanKind::option, id_include, "path"},
        {Status::ok, ScanKind::option, id_define, "X=1"},
        {Status::ok, ScanKind::option, id_include, "dir"},
        {Status::ok, ScanKind::option, id_define, nullptr},
        // An attached option never takes the following argument.
        {Status::invalid, ScanKind::option, id_include, "-I"},
        {Status::ok, ScanKind::positional, 0, "next"},
        {Status::invalid, ScanKind::option, id_include, "--include"},
        {Status::ok, ScanKind::positional, 0, "after"},
    };
    check_scan(test, Span<const Bytes>{arguments, 8}, Span<const Expected>{expected, 8});
}

void test_scan_clusters(Test& test) {
    const Bytes arguments[] = {
        literal("-vx"), literal("-vxofile"), literal("-vxo"), literal("file2"), literal("-vIpath"), literal("-xvo"),
    };
    const Expected expected[] = {
        {Status::ok, ScanKind::option, id_verbose, nullptr},
        {Status::ok, ScanKind::option, id_x, nullptr},
        {Status::ok, ScanKind::option, id_verbose, nullptr},
        {Status::ok, ScanKind::option, id_x, nullptr},
        {Status::ok, ScanKind::option, id_output, "file"},
        {Status::ok, ScanKind::option, id_verbose, nullptr},
        {Status::ok, ScanKind::option, id_x, nullptr},
        {Status::ok, ScanKind::option, id_output, "file2"},
        {Status::ok, ScanKind::option, id_verbose, nullptr},
        {Status::ok, ScanKind::option, id_include, "path"},
        // A cluster ending in a required option with nothing after it.
        {Status::ok, ScanKind::option, id_x, nullptr},
        {Status::ok, ScanKind::option, id_verbose, nullptr},
        {Status::invalid, ScanKind::option, id_output, "-xvo"},
    };
    check_scan(test, Span<const Bytes>{arguments, 6}, Span<const Expected>{expected, 13});
}

void test_scan_markers(Test& test) {
    const Bytes arguments[] = {
        literal("a"), literal("-"), literal("--"), literal("--verbose"), literal("-v"), literal("--"), literal("-"), literal("b"),
    };
    const Expected expected[] = {
        {Status::ok, ScanKind::positional, 0, "a"},
        {Status::ok, ScanKind::positional, 0, "-"},
        {Status::ok, ScanKind::positional, 0, "--verbose"},
        {Status::ok, ScanKind::positional, 0, "-v"},
        {Status::ok, ScanKind::positional, 0, "--"},
        {Status::ok, ScanKind::positional, 0, "-"},
        {Status::ok, ScanKind::positional, 0, "b"},
    };
    check_scan(test, Span<const Bytes>{arguments, 8}, Span<const Expected>{expected, 7});
    // "--" as the last argument ends the scan.
    const Bytes only_marker[] = {literal("--")};
    check_scan(test, Span<const Bytes>{only_marker, 1}, Span<const Expected>{expected, 0});
}

void test_scan_unknown(Test& test) {
    const Bytes arguments[] = {
        literal("--nope"), literal("-q"), literal("-vqx"), literal("x"), literal("--verbose=1"),
        literal("--verb"), literal("--verbosely"), literal("--=v"), literal("--quiet"),
    };
    const Expected expected[] = {
        {Status::invalid, ScanKind::option, unknown_option, "--nope"},
        {Status::invalid, ScanKind::option, unknown_option, "-q"},
        // The known prefix of a cluster is scanned; the unknown byte skips the rest.
        {Status::ok, ScanKind::option, id_verbose, nullptr},
        {Status::invalid, ScanKind::option, unknown_option, "-vqx"},
        {Status::ok, ScanKind::positional, 0, "x"},
        // A value given to a flag.
        {Status::invalid, ScanKind::option, id_verbose, "--verbose=1"},
        // Long options match only their full names.
        {Status::invalid, ScanKind::option, unknown_option, "--verb"},
        {Status::invalid, ScanKind::option, unknown_option, "--verbosely"},
        {Status::invalid, ScanKind::option, unknown_option, "--=v"},
        {Status::ok, ScanKind::option, id_quiet, nullptr},
    };
    check_scan(test, Span<const Bytes>{arguments, 9}, Span<const Expected>{expected, 10});
}

void test_scan_missing_values(Test& test) {
    const Bytes long_last[] = {literal("--output")};
    const Expected long_expected[] = {{Status::invalid, ScanKind::option, id_output, "--output"}};
    check_scan(test, Span<const Bytes>{long_last, 1}, Span<const Expected>{long_expected, 1});
    const Bytes short_last[] = {literal("-v"), literal("-o")};
    const Expected short_expected[] = {
        {Status::ok, ScanKind::option, id_verbose, nullptr},
        {Status::invalid, ScanKind::option, id_output, "-o"},
    };
    check_scan(test, Span<const Bytes>{short_last, 2}, Span<const Expected>{short_expected, 2});
    const Bytes attached_last[] = {literal("-D")};
    const Expected attached_expected[] = {{Status::invalid, ScanKind::option, id_define, "-D"}};
    check_scan(test, Span<const Bytes>{attached_last, 1}, Span<const Expected>{attached_expected, 1});
    // No arguments at all.
    check_scan(test, Span<const Bytes>{long_last, 0}, Span<const Expected>{long_expected, 0});
}

// ---- Splitting -------------------------------------------------------------------

constexpr u32 split_capacity = 16;

// Splits `text` and checks the status and every argument against `expected`
// (C strings; no expected argument holds a NUL).
void check_split(Test& test, Bytes text, ResponseQuoting quoting, Status expected_status, Span<const char* const> expected) {
    Result<Arena> made = arena_create(64 * 1024);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    Buffer<Bytes> out = buffer_in<Bytes>(arena, split_capacity);
    Status status = split_response_text(text, quoting, out, arena);
    MIR_CHECK(test, status == expected_status);
    MIR_CHECK(test, out.count == expected.count);
    if (out.count == expected.count) {
        bool same = true;
        for (usize index = 0; index < expected.count; index += 1) {
            same = same && equal(out.live()[index], c_text(expected[index]));
        }
        MIR_CHECK(test, same);
    }
    arena.destroy();
}

void test_split_windows_documented(Test& test) {
    // Microsoft, "Parsing C++ command-line arguments", the table of examples;
    // each expectation derived by hand from the rules in cli.hpp.
    const char* const first[] = {"a b c", "d", "e"};
    check_split(test, literal(R"x("a b c" d e)x"), ResponseQuoting::windows, Status::ok, Span<const char* const>{first, 3});
    const char* const second[] = {R"x(ab"c)x", R"x(\)x", "d"};
    check_split(test, literal(R"x("ab\"c" "\\" d)x"), ResponseQuoting::windows, Status::ok, Span<const char* const>{second, 3});
    const char* const third[] = {R"x(a\\\b)x", "de fg", "h"};
    check_split(test, literal(R"x(a\\\b d"e f"g h)x"), ResponseQuoting::windows, Status::ok, Span<const char* const>{third, 3});
    const char* const fourth[] = {R"x(a\"b)x", "c", "d"};
    check_split(test, literal(R"x(a\\\"b c d)x"), ResponseQuoting::windows, Status::ok, Span<const char* const>{fourth, 3});
    const char* const fifth[] = {R"x(a\\b c)x", "d", "e"};
    check_split(test, literal(R"x(a\\\\"b c" d e)x"), ResponseQuoting::windows, Status::ok, Span<const char* const>{fifth, 3});
    // "" inside quotes is one quote and the quotes continue (the table's
    // a"b"" c d, closed here because an unterminated quote is `invalid`).
    const char* const sixth[] = {R"x(ab" c d)x"};
    check_split(test, literal(R"x(a"b"" c d")x"), ResponseQuoting::windows, Status::ok, Span<const char* const>{sixth, 1});
}

void test_split_windows_edges(Test& test) {
    const char* const empty_quoted[] = {"", "a", ""};
    check_split(test, literal(R"x("" a "")x"), ResponseQuoting::windows, Status::ok, Span<const char* const>{empty_quoted, 3});
    // Single quotes are ordinary bytes; trailing backslashes are literal.
    const char* const singles[] = {"'a", "b'", R"x(c\\)x"};
    check_split(test, literal(R"x('a b' c\\)x"), ResponseQuoting::windows, Status::ok, Span<const char* const>{singles, 3});
    const char* const none[] = {""};
    check_split(test, literal(R"x("abc)x"), ResponseQuoting::windows, Status::invalid, Span<const char* const>{none, 0});
    check_split(test, literal(" \t\r\n "), ResponseQuoting::windows, Status::ok, Span<const char* const>{none, 0});
    check_split(test, literal(""), ResponseQuoting::windows, Status::ok, Span<const char* const>{none, 0});
    // A backslash run before an escaped quote inside quotes.
    const char* const inside[] = {R"x(x\"y z)x"};
    check_split(test, literal(R"x("x\\\"y z")x"), ResponseQuoting::windows, Status::ok, Span<const char* const>{inside, 1});
}

void test_split_gnu(Test& test) {
    const char* const plain[] = {"a", "b", "c"};
    check_split(test, literal("a b  c"), ResponseQuoting::gnu, Status::ok, Span<const char* const>{plain, 3});
    const char* const quoted[] = {"a b", "c d", "efg", "ab cd"};
    check_split(test, literal(R"x('a b' "c d" e'f'"g" a"b c"d)x"), ResponseQuoting::gnu, Status::ok, Span<const char* const>{quoted, 4});
    // A backslash escapes the next byte everywhere, inside single quotes too.
    const char* const escaped[] = {"a b", R"x(c\d)x", "'x'", R"x(q"r)x", "s't", R"x(u\v)x"};
    check_split(test, literal(R"x(a\ b c\\d \'x\' "q\"r" 's\'t' "u\\v")x"), ResponseQuoting::gnu, Status::ok, Span<const char* const>{escaped, 6});
    const char* const empty_quoted[] = {"", "", "a"};
    check_split(test, literal(R"x('' "" a)x"), ResponseQuoting::gnu, Status::ok, Span<const char* const>{empty_quoted, 3});
    // A backslash at the very end is dropped, as buildargv drops it.
    const char* const trailing[] = {"abc", ""};
    check_split(test, literal(R"x(abc \)x"), ResponseQuoting::gnu, Status::ok, Span<const char* const>{trailing, 2});
    const char* const none[] = {""};
    check_split(test, literal("'abc"), ResponseQuoting::gnu, Status::invalid, Span<const char* const>{none, 0});
    check_split(test, literal(R"x(a "b)x"), ResponseQuoting::gnu, Status::invalid, Span<const char* const>{plain, 1});
    check_split(test, literal(R"x('a\')x"), ResponseQuoting::gnu, Status::invalid, Span<const char* const>{none, 0});
    check_split(test, literal(" \t\n\v\f\r "), ResponseQuoting::gnu, Status::ok, Span<const char* const>{none, 0});
    check_split(test, literal(""), ResponseQuoting::gnu, Status::ok, Span<const char* const>{none, 0});
}

// Every whitespace byte of each quoting separates; every other byte, NUL
// included, is part of an argument.
void test_split_whitespace(Test& test) {
    const char* const two[] = {"a", "b"};
    for (u32 value = 0; value < 256; value += 1) {
        u8 byte = static_cast<u8>(value);
        if (byte == '\\' || byte == '"' || byte == '\'') {
            continue;
        }
        u8 text[3] = {'a', byte, 'b'};
        Bytes view = {text, 3};
        bool gnu_space = byte == ' ' || byte == '\t' || byte == '\n' || byte == '\v' || byte == '\f' || byte == '\r';
        bool windows_space = byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r';
        Result<Arena> made = arena_create(64 * 1024);
        MIR_CHECK(test, made.status == Status::ok);
        if (made.status != Status::ok) {
            return;
        }
        Arena arena = made.value;
        Buffer<Bytes> gnu = buffer_in<Bytes>(arena, 4);
        Buffer<Bytes> windows = buffer_in<Bytes>(arena, 4);
        MIR_CHECK(test, split_response_text(view, ResponseQuoting::gnu, gnu, arena) == Status::ok);
        MIR_CHECK(test, split_response_text(view, ResponseQuoting::windows, windows, arena) == Status::ok);
        if (gnu_space) {
            MIR_CHECK(test, gnu.count == 2 && equal(gnu.live()[0], c_text(two[0])) && equal(gnu.live()[1], c_text(two[1])));
        } else {
            MIR_CHECK(test, gnu.count == 1 && equal(gnu.live()[0], view));
        }
        if (windows_space) {
            MIR_CHECK(test, windows.count == 2 && equal(windows.live()[0], c_text(two[0])) && equal(windows.live()[1], c_text(two[1])));
        } else {
            MIR_CHECK(test, windows.count == 1 && equal(windows.live()[0], view));
        }
        arena.destroy();
    }
}

void test_split_limit(Test& test) {
    Result<Arena> made = arena_create(64 * 1024);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    Buffer<Bytes> out = buffer_in<Bytes>(arena, 2);
    MIR_CHECK(test, split_response_text(literal("a b c"), ResponseQuoting::gnu, out, arena) == Status::limit);
    MIR_CHECK(test, out.count == 2 && equal(out.live()[0], literal("a")) && equal(out.live()[1], literal("b")));
    out.clear();
    MIR_CHECK(test, split_response_text(literal("a b c"), ResponseQuoting::windows, out, arena) == Status::limit);
    MIR_CHECK(test, out.count == 2);
    out.clear();
    MIR_CHECK(test, split_response_text(literal("a b"), ResponseQuoting::windows, out, arena) == Status::ok);
    arena.destroy();
}

// ---- Expansion -------------------------------------------------------------------

struct TestPath {
    u8 bytes[os::path_limit];
    usize count;
};

[[nodiscard]] Bytes view(const TestPath& path) {
    Bytes bytes = {path.bytes, path.count};
    return bytes;
}

void append(TestPath& path, Bytes bytes) {
    require(path.count + bytes.count <= sizeof(path.bytes), MIR_SITE);
    MutableBytes destination = {path.bytes + path.count, bytes.count};
    copy(destination, bytes);
    path.count += bytes.count;
}

[[nodiscard]] TestPath child(const TestPath& directory, Bytes name) {
    TestPath path = directory;
    append(path, literal("/"));
    append(path, name);
    return path;
}

// "@" followed by `path`.
[[nodiscard]] TestPath reference(const TestPath& path) {
    TestPath named = {};
    append(named, literal("@"));
    append(named, view(path));
    return named;
}

// MIR_TEST_TMP/cli_expand, created; false after a failed check.
[[nodiscard]] bool test_directory(Test& test, TestPath& directory) {
    TestPath base = {};
    MutableBytes storage = {base.bytes, os::path_limit / 2};
    Result<usize> length = os::environment(literal("MIR_TEST_TMP"), storage);
    MIR_CHECK(test, length.status == Status::ok);
    if (length.status != Status::ok) {
        return false;
    }
    base.count = length.value;
    directory = child(base, literal("cli_expand"));
    Status made = os::make_directory(view(directory));
    bool usable = made == Status::ok || made == Status::exists;
    MIR_CHECK(test, usable);
    return usable;
}

// Replaces the file at `path` with `content`; false after a failed check.
[[nodiscard]] bool write_file(Test& test, Bytes path, Bytes content) {
    Status removed = os::remove(path);
    MIR_CHECK(test, removed == Status::ok || removed == Status::missing);
    Result<os::File> created = os::open(path, os::OpenMode::create_new);
    MIR_CHECK(test, created.status == Status::ok);
    if (created.status != Status::ok) {
        return false;
    }
    os::File file = created.value;
    Status written = os::write_at(file, 0, content);
    Status closed = os::close(file);
    MIR_CHECK(test, written == Status::ok && closed == Status::ok);
    return written == Status::ok && closed == Status::ok;
}

// Writes `prefix` then a GNU-quoted reference to `target`: "@path" in double
// quotes, with backslashes and quotes of the path escaped.
[[nodiscard]] Bytes with_reference(Writer& writer, Bytes prefix, const TestPath& target) {
    writer.bytes(prefix);
    writer.bytes(literal("\"@"));
    for (usize index = 0; index < target.count; index += 1) {
        u8 byte = target.bytes[index];
        if (byte == '\\' || byte == '"') {
            writer.byte('\\');
        }
        writer.byte(byte);
    }
    writer.byte('"');
    return writer.written();
}

// The files of the expansion tests.
struct Files {
    TestPath directory;
    TestPath d1;
    TestPath d2;
    TestPath d3;
    TestPath self;
    TestPath many;
    TestPath ten;
    TestPath bad;
    TestPath empty;
    TestPath blank;
    TestPath windows;
    TestPath absent;
};

[[nodiscard]] bool make_files(Test& test, Files& files) {
    if (!test_directory(test, files.directory)) {
        return false;
    }
    files.d1 = child(files.directory, literal("d1.rsp"));
    files.d2 = child(files.directory, literal("d2.rsp"));
    files.d3 = child(files.directory, literal("d3.rsp"));
    files.self = child(files.directory, literal("self.rsp"));
    files.many = child(files.directory, literal("many.rsp"));
    files.ten = child(files.directory, literal("ten.rsp"));
    files.bad = child(files.directory, literal("bad.rsp"));
    files.empty = child(files.directory, literal("empty.rsp"));
    files.blank = child(files.directory, literal("blank.rsp"));
    files.windows = child(files.directory, literal("windows.rsp"));
    files.absent = child(files.directory, literal("absent.rsp"));
    Status removed = os::remove(view(files.absent));
    MIR_CHECK(test, removed == Status::ok || removed == Status::missing);

    u8 storage[3 * os::path_limit] = {};
    MutableBytes storage_view = {storage, sizeof(storage)};
    bool written = write_file(test, view(files.d3), literal("three"));
    Writer d2_text = writer_over(storage_view);
    written = written && write_file(test, view(files.d2), with_reference(d2_text, literal("two "), files.d3));
    Writer d1_text = writer_over(storage_view);
    written = written && write_file(test, view(files.d1), with_reference(d1_text, literal("one "), files.d2));
    Writer self_text = writer_over(storage_view);
    written = written && write_file(test, view(files.self), with_reference(self_text, literal("x "), files.self));
    written = written && write_file(test, view(files.many), literal("a b c d e"));
    written = written && write_file(test, view(files.ten), literal("0123456789"));
    written = written && write_file(test, view(files.bad), literal("'abc"));
    written = written && write_file(test, view(files.empty), literal(""));
    written = written && write_file(test, view(files.blank), literal(" \n\t \r\n"));
    written = written && write_file(test, view(files.windows), literal(R"x("a b" c\d)x"));
    return written;
}

// Expands `arguments` and checks the status and, on success, every argument
// against `expected`.
void check_expansion(Test& test, Span<const Bytes> arguments, ResponseQuoting quoting, ResponseLimits limits, Status expected_status, Span<const Bytes> expected) {
    Result<Arena> made = arena_create(4 * 1024 * 1024);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    Result<Span<Bytes>> expanded = expand_response_files(arguments, quoting, limits, arena);
    MIR_CHECK(test, expanded.status == expected_status);
    if (expected_status == Status::ok && expanded.status == Status::ok) {
        bool same = expanded.value.count == expected.count;
        for (usize index = 0; same && index < expected.count; index += 1) {
            same = equal(expanded.value[index], expected[index]);
        }
        MIR_CHECK(test, same);
    }
    if (expected_status != Status::ok) {
        MIR_CHECK(test, expanded.value.count == 0);
    }
    arena.destroy();
}

void test_expand_depth(Test& test) {
    Files files = {};
    if (!make_files(test, files)) {
        return;
    }
    TestPath at_d1 = reference(files.d1);
    TestPath at_self = reference(files.self);
    const Bytes arguments[] = {literal("a"), view(at_d1), literal("z")};
    const Bytes expected[] = {literal("a"), literal("one"), literal("two"), literal("three"), literal("z")};
    // d1 is level 1, d2 level 2, d3 level 3.
    ResponseLimits exact = {3, 64, 4096};
    check_expansion(test, Span<const Bytes>{arguments, 3}, ResponseQuoting::gnu, exact, Status::ok, Span<const Bytes>{expected, 5});
    ResponseLimits short_by_one = {2, 64, 4096};
    check_expansion(test, Span<const Bytes>{arguments, 3}, ResponseQuoting::gnu, short_by_one, Status::limit, Span<const Bytes>{expected, 0});
    // A file that names itself is stopped by the depth bound.
    const Bytes itself[] = {view(at_self)};
    ResponseLimits deep = {5, 64, 4096};
    check_expansion(test, Span<const Bytes>{itself, 1}, ResponseQuoting::gnu, deep, Status::limit, Span<const Bytes>{expected, 0});
    // At depth 0 no file may be read; plain arguments pass.
    ResponseLimits flat = {0, 64, 4096};
    check_expansion(test, Span<const Bytes>{arguments, 3}, ResponseQuoting::gnu, flat, Status::limit, Span<const Bytes>{expected, 0});
    const Bytes plain[] = {literal("a"), literal("z")};
    check_expansion(test, Span<const Bytes>{plain, 2}, ResponseQuoting::gnu, flat, Status::ok, Span<const Bytes>{plain, 2});
}

void test_expand_literal(Test& test) {
    Files files = {};
    if (!make_files(test, files)) {
        return;
    }
    // A missing file and a bare "@" are kept as written.
    TestPath at_absent = reference(files.absent);
    const Bytes arguments[] = {view(at_absent), literal("@"), literal("b")};
    ResponseLimits limits = {3, 64, 4096};
    check_expansion(test, Span<const Bytes>{arguments, 3}, ResponseQuoting::gnu, limits, Status::ok, Span<const Bytes>{arguments, 3});
    // Every argument of the result is in the arena, the outer ones copied.
    Result<Arena> made = arena_create(1024 * 1024);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return;
    }
    Arena arena = made.value;
    Result<Span<Bytes>> expanded = expand_response_files(Span<const Bytes>{arguments, 3}, ResponseQuoting::gnu, limits, arena);
    MIR_CHECK(test, expanded.status == Status::ok && expanded.value.count == 3);
    if (expanded.status == Status::ok && expanded.value.count == 3) {
        uptr low = reinterpret_cast<uptr>(arena.range.base);
        uptr high = low + arena.used;
        bool inside = true;
        for (usize index = 0; index < 3; index += 1) {
            uptr at = reinterpret_cast<uptr>(expanded.value[index].data);
            inside = inside && at >= low && at + expanded.value[index].count <= high;
        }
        MIR_CHECK(test, inside);
    }
    arena.destroy();
}

void test_expand_bounds(Test& test) {
    Files files = {};
    if (!make_files(test, files)) {
        return;
    }
    TestPath at_many = reference(files.many);
    TestPath at_ten = reference(files.ten);
    TestPath at_bad = reference(files.bad);
    const Bytes many[] = {view(at_many)};
    const Bytes five[] = {literal("a"), literal("b"), literal("c"), literal("d"), literal("e")};
    ResponseLimits five_arguments = {3, 5, 4096};
    check_expansion(test, Span<const Bytes>{many, 1}, ResponseQuoting::gnu, five_arguments, Status::ok, Span<const Bytes>{five, 5});
    ResponseLimits four_arguments = {3, 4, 4096};
    check_expansion(test, Span<const Bytes>{many, 1}, ResponseQuoting::gnu, four_arguments, Status::limit, Span<const Bytes>{five, 0});
    // The outer arguments count against the bound too.
    const Bytes outer[] = {literal("p"), literal("q")};
    ResponseLimits one_argument = {3, 1, 4096};
    check_expansion(test, Span<const Bytes>{outer, 2}, ResponseQuoting::gnu, one_argument, Status::limit, Span<const Bytes>{outer, 0});

    const Bytes ten[] = {view(at_ten)};
    const Bytes ten_expected[] = {literal("0123456789")};
    ResponseLimits ten_bytes = {3, 64, 10};
    check_expansion(test, Span<const Bytes>{ten, 1}, ResponseQuoting::gnu, ten_bytes, Status::ok, Span<const Bytes>{ten_expected, 1});
    ResponseLimits nine_bytes = {3, 64, 9};
    check_expansion(test, Span<const Bytes>{ten, 1}, ResponseQuoting::gnu, nine_bytes, Status::limit, Span<const Bytes>{ten_expected, 0});

    const Bytes bad[] = {view(at_bad)};
    ResponseLimits limits = {3, 64, 4096};
    check_expansion(test, Span<const Bytes>{bad, 1}, ResponseQuoting::gnu, limits, Status::invalid, Span<const Bytes>{bad, 0});
}

void test_expand_order_and_quoting(Test& test) {
    Files files = {};
    if (!make_files(test, files)) {
        return;
    }
    TestPath at_d3 = reference(files.d3);
    TestPath at_empty = reference(files.empty);
    TestPath at_blank = reference(files.blank);
    TestPath at_windows = reference(files.windows);
    ResponseLimits limits = {3, 64, 4096};
    // Files holding nothing contribute nothing; order is kept.
    const Bytes arguments[] = {literal("p"), view(at_empty), view(at_d3), view(at_blank), literal("q")};
    const Bytes expected[] = {literal("p"), literal("three"), literal("q")};
    check_expansion(test, Span<const Bytes>{arguments, 5}, ResponseQuoting::gnu, limits, Status::ok, Span<const Bytes>{expected, 3});
    // The same file under each quoting.
    const Bytes quoted[] = {view(at_windows)};
    const Bytes windows_expected[] = {literal("a b"), literal(R"x(c\d)x")};
    check_expansion(test, Span<const Bytes>{quoted, 1}, ResponseQuoting::windows, limits, Status::ok, Span<const Bytes>{windows_expected, 2});
    const Bytes gnu_expected[] = {literal("a b"), literal("cd")};
    check_expansion(test, Span<const Bytes>{quoted, 1}, ResponseQuoting::gnu, limits, Status::ok, Span<const Bytes>{gnu_expected, 2});
}

const TestCase cli_cases[] = {
    {"cli_scan_flags", test_scan_flags},
    {"cli_scan_required", test_scan_required},
    {"cli_scan_attached", test_scan_attached},
    {"cli_scan_clusters", test_scan_clusters},
    {"cli_scan_markers", test_scan_markers},
    {"cli_scan_unknown", test_scan_unknown},
    {"cli_scan_missing_values", test_scan_missing_values},
    {"cli_split_windows_documented", test_split_windows_documented},
    {"cli_split_windows_edges", test_split_windows_edges},
    {"cli_split_gnu", test_split_gnu},
    {"cli_split_whitespace", test_split_whitespace},
    {"cli_split_limit", test_split_limit},
    {"cli_expand_depth", test_expand_depth},
    {"cli_expand_literal", test_expand_literal},
    {"cli_expand_bounds", test_expand_bounds},
    {"cli_expand_order_and_quoting", test_expand_order_and_quoting},
};

} // namespace

extern const Span<const TestCase> cli_tests = {cli_cases, sizeof(cli_cases) / sizeof(cli_cases[0])};

} // namespace mir::core
