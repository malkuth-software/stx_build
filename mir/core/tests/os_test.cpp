// MIR.Core module 2, `os`: tests against real files, threads and child
// processes, under the directory named by MIR_TEST_TMP (one subdirectory per
// test, named after it). A test that finds MIR_TEST_TMP unset fails one
// check and stops; it does not trap.
//
// Classes of fault covered: open modes against present and absent files;
// positioned transfers at the page boundaries and past the end, checked
// against an in-memory model of the file; appends from two handles;
// replacement by rename and the sibling-then-rename protocol; facts of each
// kind, identity across two spellings and across a replacement, times across
// a write; listing order by bytes (case, length, bytes above 0x7f) and the
// exact counts of the `limit` protocol; mappings at unaligned offsets across
// page boundaries; whole-file locks between two handles; reserve, commit,
// decommit and release; the path limit at path_limit - 1 and path_limit;
// threads, the parker and the clock; and child processes through pipes,
// files and the null device, with an explicit environment, a working
// directory, argument quoting, merged error output and kill.
//
// The child processes are this test program itself. Its mir_main (owned by
// the integrator) must call os_test_entry first:
//
//     int exit_code = 0;
//     if (mir::core::os_test_entry(arguments, exit_code)) {
//         return exit_code;
//     }
//
// which records arguments[0] for the spawn tests and, when arguments[1] is
// "--os-test-child", runs the child behaviour named by arguments[2] and
// returns true. The program must be started by a path that names it
// exactly (on Windows, with its .exe extension).

#include "mir/core/os.hpp"
#include "mir/core/test.hpp"

namespace mir::core::os_test_foreign {

// Declared here, for this test only: creating a symbolic link is no part of
// os. Windows has no unprivileged equivalent, so the link check is skipped
// there with a note.
#if !defined(_WIN32)
extern "C" int symlink(const char* target, const char* link_path); // <unistd.h>
#endif

} // namespace mir::core::os_test_foreign

namespace mir::core {

// See the head of this file.
bool os_test_entry(Span<Bytes> arguments, int& exit_code);

namespace {

// arguments[0] of this program, recorded by os_test_entry. It borrows the
// argument storage, which lives until the process ends.
Bytes test_program = {nullptr, 0};

// ---- Paths ---------------------------------------------------------------

struct TestPath {
    u8 bytes[os::path_limit];
    usize count;
};

[[nodiscard]] Bytes view(const TestPath& path) {
    Bytes bytes = {path.bytes, path.count};
    return bytes;
}

Bytes view(const TestPath&& path) = delete;

void append_bytes(TestPath& path, Bytes text) {
    require(text.count <= os::path_limit - path.count, MIR_SITE);
    if (text.count != 0) {
        __builtin_memcpy(path.bytes + path.count, text.data, text.count);
    }
    path.count = path.count + text.count;
}

[[nodiscard]] bool ends_with_separator(const TestPath& path) {
    if (path.count == 0) {
        return false;
    }
    u8 last = path.bytes[path.count - 1];
    return last == '/' || last == '\\';
}

void join(TestPath& path, Bytes component) {
    if (!ends_with_separator(path)) {
        append_bytes(path, literal("/"));
    }
    append_bytes(path, component);
}

[[nodiscard]] TestPath joined(const TestPath& base, Bytes component) {
    TestPath path = base;
    join(path, component);
    return path;
}

// MIR_TEST_TMP/<name>, created. False (after one failed check) when
// MIR_TEST_TMP is unset or the directory cannot be made.
[[nodiscard]] bool test_root(Test& test, Bytes name, TestPath& root) {
    TestPath base = {};
    MutableBytes storage = {base.bytes, os::path_limit / 2};
    Result<usize> length = os::environment(literal("MIR_TEST_TMP"), storage);
    MIR_CHECK(test, length.status == Status::ok);
    if (length.status != Status::ok) {
        return false;
    }
    base.count = length.value;
    join(base, name);
    Status made = os::make_directory(view(base));
    bool usable = made == Status::ok || made == Status::exists;
    MIR_CHECK(test, usable);
    root = base;
    return usable;
}

[[nodiscard]] bool ends_with(Bytes text, Bytes suffix) {
    if (suffix.count > text.count) {
        return false;
    }
    Bytes tail = {text.data + (text.count - suffix.count), suffix.count};
    return equal(tail, suffix);
}

#if defined(_WIN32) || defined(__APPLE__)
// Records that a check cannot run on this system: a line on the error
// stream names it, so the skip is never silent (test.hpp has no note).
void note_skipped(Test& test, Bytes reason) {
    Status written = os::write_err(reason);
    MIR_CHECK(test, written == Status::ok);
}
#endif

// ---- Files ---------------------------------------------------------------

void close_checked(Test& test, os::File& file) {
    Status closed = os::close(file);
    MIR_CHECK(test, closed == Status::ok);
    MIR_CHECK(test, file.handle == os::file_closed);
}

// Creates `path` holding `content`; false (after a failed check) if it
// cannot.
[[nodiscard]] bool write_new_file(Test& test, Bytes path, Bytes content) {
    Result<os::File> created = os::open(path, os::OpenMode::create_new);
    MIR_CHECK(test, created.status == Status::ok);
    if (created.status != Status::ok) {
        return false;
    }
    os::File file = created.value;
    Status written = os::write_at(file, 0, content);
    MIR_CHECK(test, written == Status::ok);
    close_checked(test, file);
    return written == Status::ok;
}

// The whole of a small file in `storage`: its length, or a failure.
[[nodiscard]] Result<usize> read_file(Bytes path, MutableBytes storage) {
    Result<os::File> opened = os::open(path, os::OpenMode::read);
    if (opened.status != Status::ok) {
        return failure<usize>(opened.status);
    }
    os::File file = opened.value;
    Result<usize> read = os::read_at(file, 0, storage);
    Status closed = os::close(file);
    if (read.status == Status::ok && closed != Status::ok) {
        return failure<usize>(closed);
    }
    return read;
}

[[nodiscard]] bool file_holds(Bytes path, Bytes expected) {
    u8 buffer[256];
    MutableBytes storage = {buffer, sizeof buffer};
    Result<usize> read = read_file(path, storage);
    if (read.status != Status::ok) {
        return false;
    }
    Bytes contents = {buffer, read.value};
    return equal(contents, expected);
}

// A byte of a test pattern at position `index`: distinct across pages, so a
// transfer or mapping displaced by a page reads different bytes.
[[nodiscard]] u8 pattern_byte(u64 index) {
    u64 mixed = index ^ (index >> 7) ^ (index >> 13);
    return static_cast<u8>(mixed * 31 + 7);
}

// ---- Tests: files --------------------------------------------------------

void test_temp_directory(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_temp_directory"), root)) {
        return;
    }
    Result<os::FileFacts> described = os::facts(view(root));
    MIR_CHECK(test, described.status == Status::ok);
    MIR_CHECK(test, described.value.kind == os::FileKind::directory);
}

void test_open_modes(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_open_modes"), root)) {
        return;
    }
    TestPath absent = joined(root, literal("absent"));
    Result<os::File> missing = os::open(view(absent), os::OpenMode::read);
    MIR_CHECK(test, missing.status == Status::missing);
    MIR_CHECK(test, missing.value.handle == os::file_closed);

    TestPath present = joined(root, literal("present"));
    MIR_CHECK(test, write_new_file(test, view(present), literal("abc")));
    Result<os::File> again = os::open(view(present), os::OpenMode::create_new);
    MIR_CHECK(test, again.status == Status::exists);
    MIR_CHECK(test, again.value.handle == os::file_closed);

    const os::OpenMode present_modes[] = {os::OpenMode::read, os::OpenMode::append, os::OpenMode::read_write};
    for (const os::OpenMode mode : present_modes) {
        Result<os::File> opened = os::open(view(present), mode);
        MIR_CHECK(test, opened.status == Status::ok);
        if (opened.status != Status::ok) {
            continue;
        }
        os::File file = opened.value;
        Result<u64> bytes = os::size(file);
        // Never truncated by opening.
        MIR_CHECK(test, bytes.status == Status::ok && bytes.value == 3);
        close_checked(test, file);
    }

    const os::OpenMode creating_modes[] = {os::OpenMode::create_new, os::OpenMode::append, os::OpenMode::read_write};
    const Bytes creating_names[] = {literal("made_by_create_new"), literal("made_by_append"), literal("made_by_read_write")};
    for (usize i = 0; i < 3; ++i) {
        TestPath path = joined(root, creating_names[i]);
        Result<os::File> opened = os::open(view(path), creating_modes[i]);
        MIR_CHECK(test, opened.status == Status::ok);
        if (opened.status != Status::ok) {
            continue;
        }
        os::File file = opened.value;
        Result<u64> bytes = os::size(file);
        MIR_CHECK(test, bytes.status == Status::ok && bytes.value == 0);
        close_checked(test, file);
        Result<os::FileFacts> described = os::facts(view(path));
        MIR_CHECK(test, described.status == Status::ok && described.value.kind == os::FileKind::file);
    }
}

void test_closed_file(Test& test) {
    os::File closed = os::closed_file();
    u8 buffer[4] = {0, 0, 0, 0};
    MutableBytes into = {buffer, sizeof buffer};
    Bytes bytes = {buffer, sizeof buffer};
    MIR_CHECK(test, os::read_at(closed, 0, into).status == Status::invalid);
    MIR_CHECK(test, os::write_at(closed, 0, bytes) == Status::invalid);
    MIR_CHECK(test, os::append(closed, bytes) == Status::invalid);
    MIR_CHECK(test, os::size(closed).status == Status::invalid);
    MIR_CHECK(test, os::sync(closed) == Status::invalid);
    MIR_CHECK(test, os::lock(closed, os::LockKind::shared, os::LockWait::try_only) == Status::invalid);
    MIR_CHECK(test, os::unlock(closed) == Status::invalid);
    MIR_CHECK(test, os::map_read(closed, 0, 1).status == Status::invalid);
    MIR_CHECK(test, os::pipe_read(closed, into).status == Status::invalid);
    MIR_CHECK(test, os::pipe_write(closed, bytes) == Status::invalid);
    MIR_CHECK(test, os::close(closed) == Status::invalid);

    TestPath root;
    if (!test_root(test, literal("os_closed_file"), root)) {
        return;
    }
    TestPath path = joined(root, literal("file"));
    Result<os::File> opened = os::open(view(path), os::OpenMode::create_new);
    MIR_CHECK(test, opened.status == Status::ok);
    if (opened.status != Status::ok) {
        return;
    }
    os::File file = opened.value;
    close_checked(test, file);
    MIR_CHECK(test, os::close(file) == Status::invalid);
}

void test_positioned_io(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_positioned_io"), root)) {
        return;
    }
    TestPath path = joined(root, literal("file"));
    Result<os::File> opened = os::open(view(path), os::OpenMode::create_new);
    MIR_CHECK(test, opened.status == Status::ok);
    if (opened.status != Status::ok) {
        return;
    }
    os::File file = opened.value;

    // The model: what the file must hold after the writes, computed here
    // independently of the system.
    constexpr usize model_bytes = 8195;
    u8 model[model_bytes];
    for (usize i = 0; i < model_bytes; ++i) {
        model[i] = 0;
    }
    const u64 offsets[] = {0, 1, 4095, 4096, 4097, 8192};
    for (const u64 offset : offsets) {
        u8 piece[3];
        for (usize k = 0; k < 3; ++k) {
            piece[k] = pattern_byte(offset * 3 + k + 1);
            model[offset + k] = piece[k];
        }
        Bytes written = {piece, 3};
        MIR_CHECK(test, os::write_at(file, offset, written) == Status::ok);
        u8 back[3] = {0, 0, 0};
        MutableBytes into = {back, 3};
        Result<usize> read = os::read_at(file, offset, into);
        MIR_CHECK(test, read.status == Status::ok && read.value == 3);
        Bytes read_back = {back, 3};
        MIR_CHECK(test, equal(read_back, written));
    }
    Result<u64> bytes = os::size(file);
    MIR_CHECK(test, bytes.status == Status::ok && bytes.value == model_bytes);

    u8 whole[model_bytes + 16];
    MutableBytes into_whole = {whole, sizeof whole};
    Result<usize> read_whole = os::read_at(file, 0, into_whole);
    MIR_CHECK(test, read_whole.status == Status::ok && read_whole.value == model_bytes);
    Bytes actual = {whole, model_bytes};
    Bytes expected = {model, model_bytes};
    MIR_CHECK(test, equal(actual, expected));

    // Past the end: a short count, then 0.
    u8 tail[8];
    MutableBytes into_tail = {tail, sizeof tail};
    Result<usize> short_read = os::read_at(file, model_bytes - 2, into_tail);
    MIR_CHECK(test, short_read.status == Status::ok && short_read.value == 2);
    Result<usize> at_end = os::read_at(file, model_bytes, into_tail);
    MIR_CHECK(test, at_end.status == Status::ok && at_end.value == 0);
    Result<usize> beyond = os::read_at(file, 1 << 20, into_tail);
    MIR_CHECK(test, beyond.status == Status::ok && beyond.value == 0);
    MutableBytes nothing = {tail, 0};
    Result<usize> empty = os::read_at(file, 0, nothing);
    MIR_CHECK(test, empty.status == Status::ok && empty.value == 0);
    close_checked(test, file);
}

void test_append_interleaving(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_append_interleaving"), root)) {
        return;
    }
    TestPath path = joined(root, literal("log"));
    Result<os::File> first = os::open(view(path), os::OpenMode::append);
    Result<os::File> second = os::open(view(path), os::OpenMode::append);
    MIR_CHECK(test, first.status == Status::ok && second.status == Status::ok);
    if (first.status != Status::ok || second.status != Status::ok) {
        return;
    }
    os::File one = first.value;
    os::File two = second.value;
    MIR_CHECK(test, os::append(one, literal("a")) == Status::ok);
    MIR_CHECK(test, os::append(two, literal("bb")) == Status::ok);
    MIR_CHECK(test, os::append(one, literal("ccc")) == Status::ok);
    MIR_CHECK(test, os::append(two, literal("dddd")) == Status::ok);
    close_checked(test, one);
    close_checked(test, two);
    MIR_CHECK(test, file_holds(view(path), literal("abbcccdddd")));
}

// The names in `directory`, sorted, into `storage`; the count, or failure.
[[nodiscard]] Result<os::ListingCounts> list(Bytes directory, u8* name_bytes, usize name_capacity, Bytes* names, usize names_capacity) {
    MutableBytes bytes = {name_bytes, name_capacity};
    Span<Bytes> slots = {names, names_capacity};
    os::ListingStorage storage = {bytes, slots};
    return os::list_directory(directory, storage);
}

void test_rename_replace(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_rename_replace"), root)) {
        return;
    }
    TestPath old_path = joined(root, literal("old"));
    TestPath target = joined(root, literal("target"));
    TestPath fresh = joined(root, literal("fresh"));
    MIR_CHECK(test, write_new_file(test, view(old_path), literal("first")));
    MIR_CHECK(test, write_new_file(test, view(target), literal("second, longer")));

    MIR_CHECK(test, os::rename_replace(view(old_path), view(target)) == Status::ok);
    MIR_CHECK(test, os::facts(view(old_path)).status == Status::missing);
    MIR_CHECK(test, file_holds(view(target), literal("first")));

    MIR_CHECK(test, os::rename_replace(view(target), view(fresh)) == Status::ok);
    MIR_CHECK(test, os::facts(view(target)).status == Status::missing);
    MIR_CHECK(test, file_holds(view(fresh), literal("first")));

    MIR_CHECK(test, os::rename_replace(view(old_path), view(target)) == Status::missing);

    // No sibling or temporary name stays behind.
    u8 name_bytes[256];
    Bytes names[8];
    Result<os::ListingCounts> listed = list(view(root), name_bytes, sizeof name_bytes, names, 8);
    MIR_CHECK(test, listed.status == Status::ok && listed.value.names == 1);
    if (listed.status == Status::ok && listed.value.names == 1) {
        MIR_CHECK(test, equal(names[0], literal("fresh")));
    }
}

void test_sibling_protocol(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_sibling_protocol"), root)) {
        return;
    }
    TestPath final_path = joined(root, literal("result"));
    TestPath sibling = joined(root, literal("result.partial"));
    Result<os::File> opened = os::open(view(sibling), os::OpenMode::create_new);
    MIR_CHECK(test, opened.status == Status::ok);
    if (opened.status != Status::ok) {
        return;
    }
    os::File file = opened.value;
    MIR_CHECK(test, os::write_at(file, 0, literal("the first half, ")) == Status::ok);
    // Partly written: nothing exists under the final name.
    MIR_CHECK(test, os::facts(view(final_path)).status == Status::missing);
    MIR_CHECK(test, os::write_at(file, 16, literal("the second half")) == Status::ok);
    MIR_CHECK(test, os::sync(file) == Status::ok);
    close_checked(test, file);
    MIR_CHECK(test, os::facts(view(final_path)).status == Status::missing);
    MIR_CHECK(test, os::rename_replace(view(sibling), view(final_path)) == Status::ok);
    MIR_CHECK(test, os::sync_directory(view(root)) == Status::ok);
    Result<os::FileFacts> described = os::facts(view(final_path));
    MIR_CHECK(test, described.status == Status::ok && described.value.size == 31);
    MIR_CHECK(test, os::facts(view(sibling)).status == Status::missing);
    MIR_CHECK(test, file_holds(view(final_path), literal("the first half, the second half")));
}

void test_facts_kinds(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_facts_kinds"), root)) {
        return;
    }
    TestPath file_path = joined(root, literal("file"));
    MIR_CHECK(test, write_new_file(test, view(file_path), literal("12345")));
    Result<os::FileFacts> file_facts = os::facts(view(file_path));
    MIR_CHECK(test, file_facts.status == Status::ok);
    MIR_CHECK(test, file_facts.value.kind == os::FileKind::file && file_facts.value.size == 5);

    TestPath directory = joined(root, literal("directory"));
    MIR_CHECK(test, os::make_directory(view(directory)) == Status::ok);
    MIR_CHECK(test, os::make_directory(view(directory)) == Status::exists);
    MIR_CHECK(test, os::make_directory(view(file_path)) == Status::exists);
    Result<os::FileFacts> directory_facts = os::facts(view(directory));
    MIR_CHECK(test, directory_facts.status == Status::ok && directory_facts.value.kind == os::FileKind::directory);

    TestPath nothing = joined(root, literal("nothing"));
    MIR_CHECK(test, os::facts(view(nothing)).status == Status::missing);

#if defined(_WIN32)
    note_skipped(test, literal("note: os_facts_kinds: the symbolic-link case is skipped on Windows (creating a link needs a privilege)\n"));
#else
    TestPath link = joined(root, literal("link"));
    char link_text[os::path_limit + 1];
    __builtin_memcpy(link_text, link.bytes, link.count);
    link_text[link.count] = 0;
    int linked = os_test_foreign::symlink("file", link_text);
    MIR_CHECK(test, linked == 0);
    Result<os::FileFacts> link_facts = os::facts(view(link));
    // Described, not followed: its own kind and identity.
    MIR_CHECK(test, link_facts.status == Status::ok && link_facts.value.kind == os::FileKind::link);
    MIR_CHECK(test, link_facts.value.identity != file_facts.value.identity);
#endif

    MIR_CHECK(test, os::remove(view(directory)) == Status::ok);
    MIR_CHECK(test, os::facts(view(directory)).status == Status::missing);
    MIR_CHECK(test, os::remove(view(file_path)) == Status::ok);
    MIR_CHECK(test, os::remove(view(file_path)) == Status::missing);
}

void test_facts_identity_and_times(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_facts_identity"), root)) {
        return;
    }
    TestPath path = joined(root, literal("f"));
    MIR_CHECK(test, write_new_file(test, view(path), literal("one")));
    // A second spelling of the same file: a "." component on Linux and
    // macOS; on Windows, whose verbatim paths do not resolve ".", the name
    // in another case (NTFS compares names without case).
#if defined(_WIN32)
    TestPath other = joined(root, literal("F"));
#else
    TestPath other = joined(root, literal("./f"));
#endif
    Result<os::FileFacts> first = os::facts(view(path));
    Result<os::FileFacts> second = os::facts(view(other));
    MIR_CHECK(test, first.status == Status::ok && second.status == Status::ok);
    MIR_CHECK(test, first.value.identity == second.value.identity);

    // Times do not go back across a write.
    Result<os::File> opened = os::open(view(path), os::OpenMode::read_write);
    MIR_CHECK(test, opened.status == Status::ok);
    if (opened.status == Status::ok) {
        os::File file = opened.value;
        MIR_CHECK(test, os::write_at(file, 3, literal(" two")) == Status::ok);
        close_checked(test, file);
    }
    Result<os::FileFacts> written = os::facts(view(path));
    MIR_CHECK(test, written.status == Status::ok);
    MIR_CHECK(test, written.value.modified_ns >= first.value.modified_ns);
    MIR_CHECK(test, written.value.changed_ns >= first.value.changed_ns);
    MIR_CHECK(test, written.value.identity == first.value.identity);
    MIR_CHECK(test, written.value.size == 7);

    // A replacement is another file.
    TestPath replacement = joined(root, literal("g"));
    MIR_CHECK(test, write_new_file(test, view(replacement), literal("three")));
    MIR_CHECK(test, os::rename_replace(view(replacement), view(path)) == Status::ok);
    Result<os::FileFacts> replaced = os::facts(view(path));
    MIR_CHECK(test, replaced.status == Status::ok);
    MIR_CHECK(test, replaced.value.identity != first.value.identity);
}

void test_listing_order(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_listing_order"), root)) {
        return;
    }
    // Created in this order; differing in case, in length, and in bytes
    // above 0x7f (UTF-8 of U+00E9, U+00FC, U+20AC). No two are equal without
    // regard to case, so case-insensitive file systems hold them all.
    const Bytes created[] = {
        literal("z"), literal("a"), literal("xx"), literal("B"), literal("\xC3\xBC"), literal("x0"),
        literal("c"), literal("\xE2\x82\xAC"), literal("x"), literal("D"), literal("xxx"), literal("\xC3\xA9"),
    };
    // Ascending unsigned byte order, then shorter first, worked out by hand
    // from the byte values: 'B' 0x42 < 'D' 0x44 < 'a' 0x61 < 'c' 0x63 <
    // 'x' 0x78 ("x" < "x0" 0x30 < "xx" < "xxx") < 'z' 0x7a < 0xC3 0xA9 <
    // 0xC3 0xBC < 0xE2.
    const Bytes expected[] = {
        literal("B"), literal("D"), literal("a"), literal("c"), literal("x"), literal("x0"),
        literal("xx"), literal("xxx"), literal("z"), literal("\xC3\xA9"), literal("\xC3\xBC"), literal("\xE2\x82\xAC"),
    };
    constexpr usize count = 12;
    for (usize i = 0; i < count; ++i) {
        TestPath path = joined(root, created[i]);
        MIR_CHECK(test, write_new_file(test, view(path), created[i]));
    }
    u8 name_bytes[256];
    Bytes names[16];
    Result<os::ListingCounts> listed = list(view(root), name_bytes, sizeof name_bytes, names, 16);
    MIR_CHECK(test, listed.status == Status::ok && listed.value.names == count);
    if (listed.status != Status::ok || listed.value.names != count) {
        return;
    }
    usize total = 0;
    for (usize i = 0; i < count; ++i) {
        MIR_CHECK(test, equal(names[i], expected[i]));
        total = total + expected[i].count;
    }
    MIR_CHECK(test, listed.value.name_bytes == total);
}

void test_listing_limit(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_listing_limit"), root)) {
        return;
    }
    TestPath full = joined(root, literal("full"));
    TestPath empty = joined(root, literal("empty"));
    MIR_CHECK(test, os::make_directory(view(full)) == Status::ok);
    MIR_CHECK(test, os::make_directory(view(empty)) == Status::ok);
    const Bytes entries[] = {literal("two"), literal("one"), literal("three")};
    for (const Bytes& entry : entries) {
        TestPath path = joined(full, entry);
        MIR_CHECK(test, write_new_file(test, view(path), entry));
    }
    // 3 names of 3 + 3 + 5 = 11 bytes.
    struct Capacity {
        usize names;
        usize bytes;
        Status status;
    };
    const Capacity capacities[] = {
        {0, 0, Status::limit},
        {3, 10, Status::limit},
        {2, 11, Status::limit},
        {2, 64, Status::limit},
        {3, 11, Status::ok},
        {8, 64, Status::ok},
    };
    for (const Capacity& capacity : capacities) {
        u8 name_bytes[64];
        Bytes names[8];
        Result<os::ListingCounts> listed = list(view(full), name_bytes, capacity.bytes, names, capacity.names);
        MIR_CHECK(test, listed.status == capacity.status);
        // On `limit` and on success alike: the exact counts.
        MIR_CHECK(test, listed.value.names == 3 && listed.value.name_bytes == 11);
        if (listed.status == Status::ok) {
            MIR_CHECK(test, equal(names[0], literal("one")));
            MIR_CHECK(test, equal(names[1], literal("three")));
            MIR_CHECK(test, equal(names[2], literal("two")));
        }
    }
    Result<os::ListingCounts> none = list(view(empty), nullptr, 0, nullptr, 0);
    MIR_CHECK(test, none.status == Status::ok && none.value.names == 0 && none.value.name_bytes == 0);
    TestPath absent_path = joined(root, literal("absent"));
    Result<os::ListingCounts> absent = list(view(absent_path), nullptr, 0, nullptr, 0);
    MIR_CHECK(test, absent.status == Status::missing);
}

void test_map_read(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_map_read"), root)) {
        return;
    }
    usize page = os::page_bytes();
    usize file_bytes = 3 * page + 100;
    Result<usize> reservation = align_up(file_bytes, page);
    MIR_CHECK(test, reservation.status == Status::ok);
    Result<u8*> buffer = os::reserve(reservation.value);
    MIR_CHECK(test, buffer.status == Status::ok);
    if (buffer.status != Status::ok) {
        return;
    }
    Status committed = os::commit(buffer.value, reservation.value);
    MIR_CHECK(test, committed == Status::ok);
    if (committed != Status::ok) {
        MIR_CHECK(test, os::release(buffer.value, reservation.value) == Status::ok);
        return;
    }
    for (usize i = 0; i < file_bytes; ++i) {
        buffer.value[i] = pattern_byte(i);
    }
    TestPath path = joined(root, literal("mapped"));
    Result<os::File> opened = os::open(view(path), os::OpenMode::create_new);
    MIR_CHECK(test, opened.status == Status::ok);
    if (opened.status != Status::ok) {
        MIR_CHECK(test, os::release(buffer.value, reservation.value) == Status::ok);
        return;
    }
    os::File file = opened.value;
    Bytes contents = {buffer.value, file_bytes};
    MIR_CHECK(test, os::write_at(file, 0, contents) == Status::ok);

    struct Window {
        u64 offset;
        usize length;
    };
    const Window windows[] = {
        {0, 1}, {1, 2}, {page - 1, 2}, {page - 3, 7}, {page + 1, page}, {2 * page - 1, page + 2}, {3 * page + 99, 1}, {0, file_bytes}, {5, file_bytes - 5},
    };
    for (const Window& window : windows) {
        Result<os::Mapping> mapped = os::map_read(file, window.offset, window.length);
        MIR_CHECK(test, mapped.status == Status::ok);
        if (mapped.status != Status::ok) {
            continue;
        }
        os::Mapping mapping = mapped.value;
        MIR_CHECK(test, mapping.bytes.count == window.length);
        Bytes expected = {buffer.value + window.offset, window.length};
        MIR_CHECK(test, equal(mapping.bytes, expected));
        MIR_CHECK(test, os::unmap(mapping) == Status::ok);
        MIR_CHECK(test, mapping.bytes.count == 0 && mapping.span == 0);
    }
    Result<os::Mapping> empty = os::map_read(file, 5, 0);
    MIR_CHECK(test, empty.status == Status::ok && empty.value.bytes.count == 0);
    os::Mapping empty_mapping = empty.value;
    MIR_CHECK(test, os::unmap(empty_mapping) == Status::ok);
    MIR_CHECK(test, os::map_read(file, file_bytes - 1, 2).status == Status::invalid);
    MIR_CHECK(test, os::map_read(file, file_bytes, 1).status == Status::invalid);
    close_checked(test, file);
    MIR_CHECK(test, os::release(buffer.value, reservation.value) == Status::ok);
}

void test_lock(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_lock"), root)) {
        return;
    }
    TestPath path = joined(root, literal("locked"));
    MIR_CHECK(test, write_new_file(test, view(path), literal("data")));
    Result<os::File> first = os::open(view(path), os::OpenMode::read_write);
    Result<os::File> second = os::open(view(path), os::OpenMode::read_write);
    MIR_CHECK(test, first.status == Status::ok && second.status == Status::ok);
    if (first.status != Status::ok || second.status != Status::ok) {
        return;
    }
    os::File one = first.value;
    os::File two = second.value;
    MIR_CHECK(test, os::lock(one, os::LockKind::exclusive, os::LockWait::wait) == Status::ok);
    MIR_CHECK(test, os::lock(two, os::LockKind::exclusive, os::LockWait::try_only) == Status::busy);
    MIR_CHECK(test, os::lock(two, os::LockKind::shared, os::LockWait::try_only) == Status::busy);
    // Advisory: the lock restricts no transfer.
    MIR_CHECK(test, os::write_at(two, 0, literal("DATA")) == Status::ok);
    MIR_CHECK(test, os::unlock(one) == Status::ok);

    MIR_CHECK(test, os::lock(two, os::LockKind::shared, os::LockWait::try_only) == Status::ok);
    MIR_CHECK(test, os::lock(one, os::LockKind::shared, os::LockWait::try_only) == Status::ok);
    MIR_CHECK(test, os::unlock(one) == Status::ok);
    MIR_CHECK(test, os::unlock(two) == Status::ok);

    // Closing the handle releases its lock.
    MIR_CHECK(test, os::lock(two, os::LockKind::exclusive, os::LockWait::try_only) == Status::ok);
    MIR_CHECK(test, os::lock(one, os::LockKind::shared, os::LockWait::try_only) == Status::busy);
    close_checked(test, two);
    MIR_CHECK(test, os::lock(one, os::LockKind::exclusive, os::LockWait::try_only) == Status::ok);
    MIR_CHECK(test, os::unlock(one) == Status::ok);
    close_checked(test, one);
}

// ---- Tests: address space, paths, threads, time ---------------------------

void test_address_space(Test& test) {
    usize page = os::page_bytes();
    MIR_CHECK(test, is_power_of_two(page) && page >= 4096);
    usize bytes = 4 * page;
    Result<u8*> reserved = os::reserve(bytes);
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    u8* base = reserved.value;
    MIR_CHECK(test, reinterpret_cast<uptr>(base) % page == 0);
    MIR_CHECK(test, os::commit(base, 2 * page) == Status::ok);
    bool zero_at_first = true;
    for (usize i = 0; i < 2 * page; ++i) {
        zero_at_first = zero_at_first && base[i] == 0;
        base[i] = pattern_byte(i);
    }
    MIR_CHECK(test, zero_at_first);
    bool kept = true;
    for (usize i = 0; i < 2 * page; ++i) {
        kept = kept && base[i] == pattern_byte(i);
    }
    MIR_CHECK(test, kept);
    MIR_CHECK(test, os::decommit(base, 2 * page) == Status::ok);
    MIR_CHECK(test, os::commit(base, 4 * page) == Status::ok);
    bool zero_after = true;
    for (usize i = 0; i < 4 * page; ++i) {
        zero_after = zero_after && base[i] == 0;
    }
    MIR_CHECK(test, zero_after);
    MIR_CHECK(test, os::release(base, bytes) == Status::ok);
}

void test_path_limit(Test& test) {
    TestPath root;
    if (!test_root(test, literal("os_path_limit"), root)) {
        return;
    }
    // root/missing/a/a/.../a of exactly path_limit - 1 bytes; "missing"
    // does not exist, so a system that sees the path reports `missing`.
    TestPath longest = joined(root, literal("missing"));
    while (longest.count + 2 <= os::path_limit - 1) {
        append_bytes(longest, literal("/a"));
    }
    if (longest.count < os::path_limit - 1) {
        append_bytes(longest, literal("a"));
    }
    MIR_CHECK(test, longest.count == os::path_limit - 1);
    Result<os::FileFacts> reached = os::facts(view(longest));
#if defined(__APPLE__)
    // macOS's own PATH_MAX is 1024: the system refuses the path itself.
    MIR_CHECK(test, reached.status == Status::limit);
    note_skipped(test, literal("note: os_path_limit: macOS refuses paths over 1023 bytes itself (ENAMETOOLONG), so `limit` is expected at path_limit - 1\n"));
#else
    MIR_CHECK(test, reached.status == Status::missing);
#endif

    TestPath too_long = longest;
    append_bytes(too_long, literal("a"));
    MIR_CHECK(test, too_long.count == os::path_limit);
    MIR_CHECK(test, os::facts(view(too_long)).status == Status::limit);
    MIR_CHECK(test, os::open(view(too_long), os::OpenMode::read).status == Status::limit);
    MIR_CHECK(test, os::make_directory(view(too_long)) == Status::limit);
    MIR_CHECK(test, os::remove(view(too_long)) == Status::limit);
    MIR_CHECK(test, os::sync_directory(view(too_long)) == Status::limit);
    MIR_CHECK(test, os::rename_replace(view(too_long), view(longest)) == Status::limit);
    MIR_CHECK(test, list(view(too_long), nullptr, 0, nullptr, 0).status == Status::limit);

    // The bound is tested before anything else about the path: a zero byte
    // inside a path of path_limit - 1 bytes is found (`invalid`); inside one
    // of path_limit bytes the length refuses it first (`limit`).
    TestPath zero_inside = longest;
    zero_inside.bytes[zero_inside.count - 1] = 0;
    MIR_CHECK(test, os::facts(view(zero_inside)).status == Status::invalid);
    TestPath zero_too_long = too_long;
    zero_too_long.bytes[zero_too_long.count - 1] = 0;
    MIR_CHECK(test, os::facts(view(zero_too_long)).status == Status::limit);
}

struct ThreadProbe {
    u32 input;
    u32 output;
};

void thread_body(void* context) {
    ThreadProbe* probe = static_cast<ThreadProbe*>(context);
    (*probe).output = (*probe).input * 3 + 1;
}

void test_threads(Test& test) {
    // Stack sizes below the minimum, at it, unaligned, and large.
    const usize stacks[] = {0, 1, usize{64} << 10, (usize{1} << 20) + 1};
    ThreadProbe probes[4];
    os::Thread threads[4];
    bool started[4] = {false, false, false, false};
    for (usize i = 0; i < 4; ++i) {
        probes[i].input = static_cast<u32>(i + 10);
        probes[i].output = 0;
        Result<os::Thread> made = os::thread_start(thread_body, &probes[i], stacks[i]);
        MIR_CHECK(test, made.status == Status::ok && made.value.handle != 0);
        threads[i] = made.value;
        started[i] = made.status == Status::ok;
    }
    for (usize i = 0; i < 4; ++i) {
        if (!started[i]) {
            continue;
        }
        MIR_CHECK(test, os::thread_join(threads[i]) == Status::ok);
        MIR_CHECK(test, threads[i].handle == 0);
        MIR_CHECK(test, probes[i].output == probes[i].input * 3 + 1);
        MIR_CHECK(test, os::thread_join(threads[i]) == Status::invalid);
    }
    MIR_CHECK(test, os::processor_count() >= 1);
}

struct ParkProbe {
    os::Parker parker;
    Atomic<u32> stage; // 0 before, 1 about to park, 2 woken
};

void park_body(void* context) {
    ParkProbe* probe = static_cast<ParkProbe*>(context);
    (*probe).stage.store(1, MemoryOrder::release);
    os::park((*probe).parker);
    (*probe).stage.store(2, MemoryOrder::release);
}

// Spins until `stage` reads `value` or `limit_ns` passes; true if it did.
[[nodiscard]] bool await_stage(const Atomic<u32>& stage, u32 value, u64 limit_ns) {
    u64 start = os::monotonic_ns();
    while (stage.load(MemoryOrder::acquire) != value) {
        if (os::monotonic_ns() - start > limit_ns) {
            return false;
        }
    }
    return true;
}

void test_parker(Test& test) {
    constexpr u64 ten_seconds = 10000000000ULL;
    constexpr u64 twenty_milliseconds = 20000000ULL;
    ParkProbe probe = {};
    MIR_CHECK(test, os::parker_init(probe.parker) == Status::ok);

    // Woken before parking: the token is kept, park returns at once.
    os::unpark(probe.parker);
    os::park(probe.parker);

    // Woken after parking (the thread has had time to park).
    probe.stage.store(0, MemoryOrder::relaxed);
    Result<os::Thread> made = os::thread_start(park_body, &probe, 0);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status == Status::ok) {
        os::Thread thread = made.value;
        MIR_CHECK(test, await_stage(probe.stage, 1, ten_seconds));
        u64 settle = os::monotonic_ns();
        while (os::monotonic_ns() - settle < twenty_milliseconds) {
        }
        MIR_CHECK(test, probe.stage.load(MemoryOrder::acquire) == 1);
        os::unpark(probe.parker);
        MIR_CHECK(test, os::thread_join(thread) == Status::ok);
        MIR_CHECK(test, probe.stage.load(MemoryOrder::acquire) == 2);
    }
    os::parker_destroy(probe.parker);
}

void test_monotonic(Test& test) {
    u64 previous = os::monotonic_ns();
    bool ordered = true;
    for (u32 i = 0; i < 1000; ++i) {
        u64 now = os::monotonic_ns();
        ordered = ordered && now >= previous;
        previous = now;
    }
    MIR_CHECK(test, ordered);
}

// ---- Tests: processes ----------------------------------------------------

[[nodiscard]] bool is_absolute(Bytes path) {
#if defined(_WIN32)
    bool drive = path.count >= 3 && path[1] == ':' && (path[2] == '\\' || path[2] == '/');
    bool share = path.count >= 2 && (path[0] == '\\' || path[0] == '/') && (path[1] == '\\' || path[1] == '/');
    return drive || share;
#else
    return path.count >= 1 && path[0] == '/';
#endif
}

// This program's absolute path, for spawning itself; false (after a failed
// check) when os_test_entry has not recorded it.
[[nodiscard]] bool child_program(Test& test, TestPath& program) {
    MIR_CHECK(test, test_program.count != 0);
    if (test_program.count == 0) {
        return false;
    }
    program.count = 0;
    if (!is_absolute(test_program)) {
        MutableBytes storage = {program.bytes, os::path_limit / 2};
        Result<usize> directory = os::current_directory(storage);
        MIR_CHECK(test, directory.status == Status::ok);
        if (directory.status != Status::ok) {
            return false;
        }
        program.count = directory.value;
        join(program, test_program);
        return true;
    }
    append_bytes(program, test_program);
    return true;
}

[[nodiscard]] os::StreamSpec stream(os::StreamKind kind) {
    os::StreamSpec spec = {kind, os::closed_file()};
    return spec;
}

constexpr usize child_environment_limit = 4;

// The environment a test gives a child, owned by the test for the life of
// the command that borrows it.
struct ChildEnvironment {
    Bytes entries[child_environment_limit];
    u8 emulator_entry[os::path_limit];
};

// `given`, followed by "QEMU_LD_PREFIX=<value>" when this process has that
// variable. Under emulation (binfmt_misc running a foreign-architecture
// child under qemu-user) qemu finds the target's dynamic loader through it,
// and an explicit child environment would drop it. The span borrows
// `storage` and the elements of `given`.
[[nodiscard]] Span<const Bytes> child_environment(Span<const Bytes> given, ChildEnvironment& storage) {
    require(given.count < child_environment_limit, MIR_SITE);
    for (usize i = 0; i < given.count; ++i) {
        storage.entries[i] = given[i];
    }
    usize count = given.count;
    Bytes prefix = literal("QEMU_LD_PREFIX=");
    __builtin_memcpy(storage.emulator_entry, prefix.data, prefix.count);
    MutableBytes value = {storage.emulator_entry + prefix.count, os::path_limit - prefix.count};
    Result<usize> found = os::environment(literal("QEMU_LD_PREFIX"), value);
    if (found.status == Status::ok) {
        Bytes entry = {storage.emulator_entry, prefix.count + found.value};
        storage.entries[count] = entry;
        count = count + 1;
    }
    Span<const Bytes> environment = {storage.entries, count};
    return environment;
}

[[nodiscard]] os::Command child_command(const TestPath& program, Span<const Bytes> arguments, Span<const Bytes> environment) {
    Bytes no_directory = {nullptr, 0};
    os::Command command = {view(program), arguments, environment, no_directory, stream(os::StreamKind::null), stream(os::StreamKind::null), stream(os::StreamKind::null)};
    return command;
}

// Everything from a pipe end until its end, into `storage`: the length, or
// `limit` when the storage fills first.
[[nodiscard]] Result<usize> read_all(os::File pipe, MutableBytes storage) {
    usize total = 0;
    while (true) {
        if (total == storage.count) {
            return failure<usize>(Status::limit, total);
        }
        MutableBytes rest = {storage.data + total, storage.count - total};
        Result<usize> read = os::pipe_read(pipe, rest);
        if (read.status != Status::ok) {
            return read;
        }
        if (read.value == 0) {
            return success(total);
        }
        total = total + read.value;
    }
}

[[nodiscard]] bool exited_with(Result<os::Exit> ended, i32 code) {
    return ended.status == Status::ok && ended.value.kind == os::ExitKind::code && ended.value.value == code;
}

void close_open(Test& test, os::File& file) {
    if (file.handle != os::file_closed) {
        close_checked(test, file);
    }
}

void test_spawn_echo(Test& test) {
    TestPath program;
    if (!child_program(test, program)) {
        return;
    }
    const Bytes arguments[] = {literal("--os-test-child"), literal("echo"), literal("7")};
    Span<const Bytes> argument_span = {arguments, 3};
    Span<const Bytes> nothing_given = {nullptr, 0};
    ChildEnvironment child_storage = {};
    Span<const Bytes> no_environment = child_environment(nothing_given, child_storage);
    os::Command command = child_command(program, argument_span, no_environment);
    command.input = stream(os::StreamKind::pipe);
    command.output = stream(os::StreamKind::pipe);
    command.error = stream(os::StreamKind::pipe);
    Result<os::Process> started = os::spawn(command);
    MIR_CHECK(test, started.status == Status::ok);
    if (started.status != Status::ok) {
        return;
    }
    os::Process process = started.value;
    MIR_CHECK(test, process.input.handle != os::file_closed && process.output.handle != os::file_closed && process.error.handle != os::file_closed);
    Bytes message = literal("through the pipe and back\n");
    MIR_CHECK(test, os::pipe_write(process.input, message) == Status::ok);
    close_checked(test, process.input);
    u8 buffer[256];
    MutableBytes storage = {buffer, sizeof buffer};
    Result<usize> echoed = read_all(process.output, storage);
    MIR_CHECK(test, echoed.status == Status::ok);
    Bytes received = {buffer, echoed.value};
    MIR_CHECK(test, equal(received, message));
    Result<usize> errors = read_all(process.error, storage);
    MIR_CHECK(test, errors.status == Status::ok && errors.value == 0);
    close_checked(test, process.output);
    close_checked(test, process.error);
    MIR_CHECK(test, exited_with(os::wait(process), 7));
    MIR_CHECK(test, process.handle == 0);
    MIR_CHECK(test, os::wait(process).status == Status::invalid);

    // The extreme exit codes, every stream at the null device.
    const Bytes codes[] = {literal("0"), literal("255")};
    const i32 values[] = {0, 255};
    for (usize i = 0; i < 2; ++i) {
        const Bytes quiet[] = {literal("--os-test-child"), literal("echo"), codes[i]};
        Span<const Bytes> quiet_span = {quiet, 3};
        os::Command silent = child_command(program, quiet_span, no_environment);
        Result<os::Process> run = os::spawn(silent);
        MIR_CHECK(test, run.status == Status::ok);
        if (run.status != Status::ok) {
            continue;
        }
        os::Process child = run.value;
        MIR_CHECK(test, child.input.handle == os::file_closed && child.output.handle == os::file_closed);
        MIR_CHECK(test, exited_with(os::wait(child), values[i]));
    }

    // A program that does not exist starts nothing.
    TestPath absent = program;
    append_bytes(absent, literal(".absent"));
    os::Command nothing = child_command(absent, argument_span, no_environment);
    nothing.output = stream(os::StreamKind::pipe);
    Result<os::Process> refused = os::spawn(nothing);
    MIR_CHECK(test, refused.status == Status::missing);
    MIR_CHECK(test, refused.value.handle == 0 && refused.value.output.handle == os::file_closed);
}

void test_spawn_environment_and_directory(Test& test) {
    TestPath program;
    if (!child_program(test, program)) {
        return;
    }
    TestPath root;
    if (!test_root(test, literal("os_spawn_directory"), root)) {
        return;
    }
    const Bytes environment[] = {literal("MIR_OS_CHILD=a value with spaces"), literal("OTHER=1")};
    // Exactly these two entries, and QEMU_LD_PREFIX when the tests run under
    // emulation (see child_environment), which neither check below names.
    Span<const Bytes> given = {environment, 2};
    ChildEnvironment child_storage = {};
    Span<const Bytes> environment_span = child_environment(given, child_storage);
    u8 buffer[512];
    MutableBytes storage = {buffer, sizeof buffer};

    // Given variables are seen; nothing else is inherited.
    const Bytes names[] = {literal("MIR_OS_CHILD"), literal("MIR_TEST_TMP")};
    const Bytes values[] = {literal("a value with spaces"), literal("<missing>")};
    for (usize i = 0; i < 2; ++i) {
        const Bytes arguments[] = {literal("--os-test-child"), literal("env"), names[i]};
        Span<const Bytes> argument_span = {arguments, 3};
        os::Command command = child_command(program, argument_span, environment_span);
        command.output = stream(os::StreamKind::pipe);
        Result<os::Process> started = os::spawn(command);
        MIR_CHECK(test, started.status == Status::ok);
        if (started.status != Status::ok) {
            continue;
        }
        os::Process process = started.value;
        Result<usize> read = read_all(process.output, storage);
        Bytes received = {buffer, read.value};
        MIR_CHECK(test, read.status == Status::ok && equal(received, values[i]));
        close_checked(test, process.output);
        MIR_CHECK(test, exited_with(os::wait(process), 0));
    }

    // The working directory.
    TestPath directory = joined(root, literal("work_here"));
    MIR_CHECK(test, os::make_directory(view(directory)) == Status::ok);
    const Bytes cwd_arguments[] = {literal("--os-test-child"), literal("cwd")};
    Span<const Bytes> cwd_span = {cwd_arguments, 2};
    os::Command in_directory = child_command(program, cwd_span, environment_span);
    in_directory.working_directory = view(directory);
    in_directory.output = stream(os::StreamKind::pipe);
    Result<os::Process> started = os::spawn(in_directory);
    MIR_CHECK(test, started.status == Status::ok);
    if (started.status == Status::ok) {
        os::Process process = started.value;
        Result<usize> read = read_all(process.output, storage);
        Bytes received = {buffer, read.value};
        // The system may resolve links in the directory's spelling (macOS
        // /tmp is /private/tmp); its last component is what was asked.
        MIR_CHECK(test, read.status == Status::ok && ends_with(received, literal("work_here")));
        close_checked(test, process.output);
        MIR_CHECK(test, exited_with(os::wait(process), 0));
    }
}

void test_spawn_arguments(Test& test) {
    TestPath program;
    if (!child_program(test, program)) {
        return;
    }
    // Arguments that a command line must quote and escape (Windows) and that
    // must pass through unchanged everywhere: empty, spaces, a tab, quotes,
    // backslashes before a quote and at the end, and UTF-8.
    const Bytes passed[] = {
        literal("--os-test-child"), literal("args"), literal(""), literal("two words"), literal("tab\there"),
        literal("quote\"inside"), literal("back\\slash"), literal("trailing\\"), literal("\\\"both"), literal("\\\\\""),
        literal("\xC3\xBC\xE2\x82\xAC"),
    };
    constexpr usize count = 11;
    Span<const Bytes> argument_span = {passed, count};
    Span<const Bytes> nothing_given = {nullptr, 0};
    ChildEnvironment child_storage = {};
    Span<const Bytes> no_environment = child_environment(nothing_given, child_storage);
    os::Command command = child_command(program, argument_span, no_environment);
    command.output = stream(os::StreamKind::pipe);
    Result<os::Process> started = os::spawn(command);
    MIR_CHECK(test, started.status == Status::ok);
    if (started.status != Status::ok) {
        return;
    }
    os::Process process = started.value;
    u8 buffer[512];
    MutableBytes storage = {buffer, sizeof buffer};
    Result<usize> read = read_all(process.output, storage);
    close_checked(test, process.output);
    MIR_CHECK(test, exited_with(os::wait(process), 0));
    MIR_CHECK(test, read.status == Status::ok);
    if (read.status != Status::ok) {
        return;
    }
    // The child writes each argument after "args" followed by a newline.
    usize at = 0;
    for (usize i = 2; i < count; ++i) {
        Bytes expected = passed[i];
        bool fits = at + expected.count + 1 <= read.value;
        MIR_CHECK(test, fits);
        if (!fits) {
            return;
        }
        Bytes got = {buffer + at, expected.count};
        MIR_CHECK(test, equal(got, expected) && buffer[at + expected.count] == '\n');
        at = at + expected.count + 1;
    }
    MIR_CHECK(test, at == read.value);
}

void test_spawn_streams(Test& test) {
    TestPath program;
    if (!child_program(test, program)) {
        return;
    }
    TestPath root;
    if (!test_root(test, literal("os_spawn_streams"), root)) {
        return;
    }
    Span<const Bytes> nothing_given = {nullptr, 0};
    ChildEnvironment child_storage = {};
    Span<const Bytes> no_environment = child_environment(nothing_given, child_storage);
    const Bytes both[] = {literal("--os-test-child"), literal("both")};
    Span<const Bytes> both_span = {both, 2};
    u8 buffer[256];
    MutableBytes storage = {buffer, sizeof buffer};

    // The error stream merged into the output pipe, in write order.
    os::Command merged = child_command(program, both_span, no_environment);
    merged.output = stream(os::StreamKind::pipe);
    merged.error = stream(os::StreamKind::merge_with_output);
    Result<os::Process> started = os::spawn(merged);
    MIR_CHECK(test, started.status == Status::ok);
    if (started.status == Status::ok) {
        os::Process process = started.value;
        MIR_CHECK(test, process.error.handle == os::file_closed);
        Result<usize> read = read_all(process.output, storage);
        Bytes received = {buffer, read.value};
        MIR_CHECK(test, read.status == Status::ok && equal(received, literal("outerr")));
        close_checked(test, process.output);
        MIR_CHECK(test, exited_with(os::wait(process), 0));
    }

    // The output stream into a file the parent keeps open; the error stream
    // to the null device.
    TestPath path = joined(root, literal("output"));
    Result<os::File> opened = os::open(view(path), os::OpenMode::create_new);
    MIR_CHECK(test, opened.status == Status::ok);
    if (opened.status == Status::ok) {
        os::File file = opened.value;
        os::Command to_file = child_command(program, both_span, no_environment);
        to_file.output.kind = os::StreamKind::file;
        to_file.output.file = file;
        Result<os::Process> run = os::spawn(to_file);
        MIR_CHECK(test, run.status == Status::ok);
        if (run.status == Status::ok) {
            os::Process process = run.value;
            MIR_CHECK(test, exited_with(os::wait(process), 0));
        }
        Result<u64> bytes = os::size(file);
        MIR_CHECK(test, bytes.status == Status::ok && bytes.value == 3);
        close_checked(test, file);
        MIR_CHECK(test, file_holds(view(path), literal("out")));
    }

    // Merging is for the error stream only, and a file stream needs a file.
    os::Command wrong = child_command(program, both_span, no_environment);
    wrong.output = stream(os::StreamKind::merge_with_output);
    MIR_CHECK(test, os::spawn(wrong).status == Status::invalid);
    os::Command closed = child_command(program, both_span, no_environment);
    closed.input = stream(os::StreamKind::file);
    MIR_CHECK(test, os::spawn(closed).status == Status::invalid);
}

void test_spawn_kill(Test& test) {
    TestPath program;
    if (!child_program(test, program)) {
        return;
    }
    const Bytes arguments[] = {literal("--os-test-child"), literal("echo"), literal("3")};
    Span<const Bytes> argument_span = {arguments, 3};
    Span<const Bytes> nothing_given = {nullptr, 0};
    ChildEnvironment child_storage = {};
    Span<const Bytes> no_environment = child_environment(nothing_given, child_storage);
    os::Command command = child_command(program, argument_span, no_environment);
    command.input = stream(os::StreamKind::pipe);
    command.output = stream(os::StreamKind::pipe);
    Result<os::Process> started = os::spawn(command);
    MIR_CHECK(test, started.status == Status::ok);
    if (started.status != Status::ok) {
        return;
    }
    os::Process process = started.value;
    // The child blocks reading its input, which stays open.
    MIR_CHECK(test, os::kill(process) == Status::ok);
    Result<os::Exit> ended = os::wait(process);
    MIR_CHECK(test, ended.status == Status::ok);
#if defined(_WIN32)
    MIR_CHECK(test, ended.value.kind == os::ExitKind::code && ended.value.value == 137);
#else
    // SIGKILL is 9 on Linux and macOS.
    MIR_CHECK(test, ended.value.kind == os::ExitKind::signal && ended.value.value == 9);
#endif
    MIR_CHECK(test, os::kill(process) == Status::invalid);
    close_open(test, process.input);
    close_open(test, process.output);
}

// ---- The child -----------------------------------------------------------

[[nodiscard]] i32 parse_code(Bytes text) {
    i32 value = 0;
    for (usize i = 0; i < text.count; ++i) {
        value = value * 10 + static_cast<i32>(text[i] - '0');
    }
    return value;
}

// The behaviours of a child started by the spawn tests; the exit code.
[[nodiscard]] int run_child(Span<Bytes> arguments) {
    if (arguments.count < 3) {
        return 100;
    }
    Bytes behaviour = arguments[2];
    if (equal(behaviour, literal("echo")) && arguments.count == 4) {
        u8 buffer[4096];
        MutableBytes storage = {buffer, sizeof buffer};
        while (true) {
            Result<usize> read = os::read_in(storage);
            if (read.status != Status::ok) {
                return 101;
            }
            if (read.value == 0) {
                break;
            }
            Bytes piece = {buffer, read.value};
            if (os::write_out(piece) != Status::ok) {
                return 102;
            }
        }
        return parse_code(arguments[3]);
    }
    if (equal(behaviour, literal("env")) && arguments.count == 4) {
        u8 buffer[512];
        MutableBytes storage = {buffer, sizeof buffer};
        Result<usize> value = os::environment(arguments[3], storage);
        Bytes shown = literal("<missing>");
        if (value.status == Status::ok) {
            Bytes found = {buffer, value.value};
            shown = found;
        } else if (value.status != Status::missing) {
            return 103;
        }
        return os::write_out(shown) == Status::ok ? 0 : 104;
    }
    if (equal(behaviour, literal("cwd"))) {
        u8 buffer[os::path_limit];
        MutableBytes storage = {buffer, sizeof buffer};
        Result<usize> directory = os::current_directory(storage);
        if (directory.status != Status::ok) {
            return 105;
        }
        Bytes shown = {buffer, directory.value};
        return os::write_out(shown) == Status::ok ? 0 : 106;
    }
    if (equal(behaviour, literal("both"))) {
        if (os::write_out(literal("out")) != Status::ok) {
            return 107;
        }
        return os::write_err(literal("err")) == Status::ok ? 0 : 108;
    }
    if (equal(behaviour, literal("args"))) {
        for (usize i = 3; i < arguments.count; ++i) {
            if (os::write_out(arguments[i]) != Status::ok || os::write_out(literal("\n")) != Status::ok) {
                return 109;
            }
        }
        return 0;
    }
    return 110;
}

const TestCase os_cases[] = {
    {"os_temp_directory", test_temp_directory},
    {"os_open_modes", test_open_modes},
    {"os_closed_file", test_closed_file},
    {"os_positioned_io", test_positioned_io},
    {"os_append_interleaving", test_append_interleaving},
    {"os_rename_replace", test_rename_replace},
    {"os_sibling_protocol", test_sibling_protocol},
    {"os_facts_kinds", test_facts_kinds},
    {"os_facts_identity_and_times", test_facts_identity_and_times},
    {"os_listing_order", test_listing_order},
    {"os_listing_limit", test_listing_limit},
    {"os_map_read", test_map_read},
    {"os_lock", test_lock},
    {"os_address_space", test_address_space},
    {"os_path_limit", test_path_limit},
    {"os_threads", test_threads},
    {"os_parker", test_parker},
    {"os_monotonic", test_monotonic},
    {"os_spawn_echo", test_spawn_echo},
    {"os_spawn_environment_and_directory", test_spawn_environment_and_directory},
    {"os_spawn_arguments", test_spawn_arguments},
    {"os_spawn_streams", test_spawn_streams},
    {"os_spawn_kill", test_spawn_kill},
};

} // namespace

bool os_test_entry(Span<Bytes> arguments, int& exit_code) {
    if (arguments.count >= 1) {
        test_program = arguments[0];
    }
    if (arguments.count >= 2 && equal(arguments[1], literal("--os-test-child"))) {
        exit_code = run_child(arguments);
        return true;
    }
    return false;
}

extern const Span<const TestCase> os_tests = {os_cases, sizeof(os_cases) / sizeof(os_cases[0])};

} // namespace mir::core
