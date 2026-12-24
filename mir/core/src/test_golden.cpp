// MIR.Core module 11, `test`: the golden-file comparison of test.hpp.
// `check_golden` reads MIR_TEST_REGENERATE and MIR_TEST_DATA and hands the
// directories to `check_golden_at`, which does the work; tests/test_test.cpp
// calls check_golden_at directly with directories of its own, since a test
// cannot set its process's environment.

#include "mir/core/memory.hpp"
#include "mir/core/os.hpp"
#include "mir/core/test.hpp"
#include "mir/core/text.hpp"

namespace mir::core {

// The comparison with explicit directories: regenerate into
// `regenerate_directory` when it is not empty, else compare with the file
// under `data_directory` (empty meaning MIR_TEST_DATA is not set). Declared
// again, identically, in tests/test_test.cpp; the mangled name carries the
// parameter types, so a mismatch fails at the link.
void check_golden_at(Test& test, Bytes data_directory, Bytes regenerate_directory, Bytes name, Bytes actual, Site site);

namespace {

// A note: "golden " + a name of up to a path + a reason.
constexpr usize note_bytes = os::path_limit + 256;

// Storage for a note, owned by the failing call for the time of its note.
struct NoteStorage {
    u8 bytes[note_bytes];
};

// A writer over `storage` holding "golden <name>: ".
[[nodiscard]] Writer begin_note(NoteStorage& storage, Bytes name) {
    MutableBytes into = {storage.bytes, sizeof(storage.bytes)};
    Writer writer = writer_over(into);
    writer.bytes(literal("golden "));
    writer.bytes(name);
    writer.bytes(literal(": "));
    return writer;
}

// Records the failed check at `site`, then the note `writer` holds.
void record_failure(Test& test, Site site, const Writer& writer) {
    check(test, false, site);
    note(test, writer.written());
}

[[nodiscard]] Bytes status_name(Status status) {
    switch (status) {
    case Status::ok:
        return literal("ok");
    case Status::missing:
        return literal("missing");
    case Status::exists:
        return literal("exists");
    case Status::denied:
        return literal("denied");
    case Status::busy:
        return literal("busy");
    case Status::limit:
        return literal("limit");
    case Status::corrupt:
        return literal("corrupt");
    case Status::invalid:
        return literal("invalid");
    case Status::unsupported:
        return literal("unsupported");
    case Status::io:
        return literal("io");
    case Status::interrupted:
        return literal("interrupted");
    case Status::exhausted:
        return literal("exhausted");
    }
    return literal("unknown");
}

// "golden <name>: <reason>".
void fail(Test& test, Bytes name, Site site, Bytes reason) {
    NoteStorage storage = {};
    Writer writer = begin_note(storage, name);
    writer.bytes(reason);
    record_failure(test, site, writer);
}

// "golden <name>: <reason> (<status>)".
void fail_status(Test& test, Bytes name, Site site, Bytes reason, Status status) {
    NoteStorage storage = {};
    Writer writer = begin_note(storage, name);
    writer.bytes(reason);
    writer.bytes(literal(" ("));
    writer.bytes(status_name(status));
    writer.bytes(literal(")"));
    record_failure(test, site, writer);
}

[[nodiscard]] bool name_byte(u8 byte) {
    bool lower = byte >= 'a' && byte <= 'z';
    bool upper = byte >= 'A' && byte <= 'Z';
    bool digit = byte >= '0' && byte <= '9';
    bool mark = byte == '.' || byte == '_' || byte == '-' || byte == '/';
    bool allowed = lower || upper || digit || mark;
    return allowed;
}

// A relative path of [A-Za-z0-9._-/]: not empty, no empty segment (so no
// leading, trailing or doubled '/'), no ".." segment.
[[nodiscard]] bool valid_name(Bytes name) {
    if (name.count == 0) {
        return false;
    }
    usize segment_start = 0;
    for (usize index = 0; index <= name.count; ++index) {
        bool at_end = index == name.count;
        if (!at_end && !name_byte(name[index])) {
            return false;
        }
        if (at_end || name[index] == '/') {
            Bytes segment = {name.data + segment_start, index - segment_start};
            if (segment.count == 0 || equal(segment, literal(".."))) {
                return false;
            }
            segment_start = index + 1;
        }
    }
    return true;
}

// A path under construction in storage of os::path_limit bytes.
struct PathStorage {
    u8 bytes[os::path_limit];
};

// "<directory>/golden/<name><suffix>" in `storage`; `limit` when it would
// not be shorter than os::path_limit.
[[nodiscard]] Result<Bytes> golden_path(PathStorage& storage, Bytes directory, Bytes name, Bytes suffix) {
    MutableBytes into = {storage.bytes, sizeof(storage.bytes)};
    Writer writer = writer_over(into);
    writer.bytes(directory);
    writer.bytes(literal("/golden/"));
    writer.bytes(name);
    writer.bytes(suffix);
    Bytes path = writer.written();
    if (writer.truncated || path.count >= os::path_limit) {
        return failure<Bytes>(Status::limit);
    }
    return success(path);
}

// The first index where `a` and `b` differ, or the shorter count.
[[nodiscard]] usize first_difference(Bytes a, Bytes b) {
    usize shorter = minimum(a.count, b.count);
    usize index = 0;
    while (index != shorter && a[index] == b[index]) {
        ++index;
    }
    return index;
}

// Writes `actual` to `path` through `temporary` and a rename, after
// creating every missing directory of `path` from `directory` on. On failure
// the temporary file is removed and `path` is as it was.
void regenerate(Test& test, Bytes directory, Bytes name, Bytes actual, Site site) {
    PathStorage path_storage = {};
    PathStorage temporary_storage = {};
    Result<Bytes> path = golden_path(path_storage, directory, name, literal(""));
    Result<Bytes> temporary = golden_path(temporary_storage, directory, name, literal(".tmp"));
    if (path.status != Status::ok || temporary.status != Status::ok) {
        fail(test, name, site, literal("path too long"));
        return;
    }
    // Each '/' from the one after `directory` ends a directory of the path:
    // `directory` itself, then golden/ and the name's own directories.
    usize last_separator = directory.count;
    for (usize index = directory.count; index != path.value.count; ++index) {
        if (path.value[index] != '/') {
            continue;
        }
        last_separator = index;
        Bytes prefix = {path.value.data, index};
        Status made = os::make_directory(prefix);
        if (made != Status::ok && made != Status::exists) {
            fail_status(test, name, site, literal("cannot create a directory"), made);
            return;
        }
    }
    Status stale = os::remove(temporary.value);
    static_cast<void>(stale);  // a leftover from an interrupted run, usually absent
    Result<os::File> opened = os::open(temporary.value, os::OpenMode::create_new);
    if (opened.status != Status::ok) {
        fail_status(test, name, site, literal("cannot create the temporary file"), opened.status);
        return;
    }
    os::File file = opened.value;
    Status written = os::write_at(file, 0, actual);
    Status synced = Status::ok;
    if (written == Status::ok) {
        synced = os::sync(file);
    }
    Status closed = os::close(file);
    Status renamed = Status::ok;
    bool complete = written == Status::ok && synced == Status::ok && closed == Status::ok;
    if (complete) {
        renamed = os::rename_replace(temporary.value, path.value);
    }
    if (!complete || renamed != Status::ok) {
        Status removed = os::remove(temporary.value);
        static_cast<void>(removed);  // the write's failure is the one reported
        Status reported = renamed;
        if (written != Status::ok) {
            reported = written;
        } else if (synced != Status::ok) {
            reported = synced;
        } else if (closed != Status::ok) {
            reported = closed;
        }
        fail_status(test, name, site, literal("cannot write"), reported);
        return;
    }
    Bytes parent = {path.value.data, last_separator};
    Status durable = os::sync_directory(parent);
    if (durable != Status::ok) {
        fail_status(test, name, site, literal("cannot sync the directory"), durable);
        return;
    }
    check(test, true, site);
    NoteStorage storage = {};
    MutableBytes into = {storage.bytes, sizeof(storage.bytes)};
    Writer writer = writer_over(into);
    writer.bytes(literal("regenerated "));
    writer.bytes(name);
    note(test, writer.written());
}

// Reads the whole of `file`, of `size` bytes, into `into`; `io` if it ends
// early.
[[nodiscard]] Status read_whole(os::File file, MutableBytes into) {
    usize done = 0;
    while (done != into.count) {
        MutableBytes rest = {into.data + done, into.count - done};
        Result<usize> read = os::read_at(file, done, rest);
        if (read.status != Status::ok) {
            return read.status;
        }
        if (read.value == 0) {
            return Status::io;
        }
        done += read.value;
    }
    return Status::ok;
}

// Compares `actual` with <directory>/golden/<name>, read into an arena of
// this call.
void compare(Test& test, Bytes directory, Bytes name, Bytes actual, Site site) {
    PathStorage path_storage = {};
    Result<Bytes> path = golden_path(path_storage, directory, name, literal(""));
    if (path.status != Status::ok) {
        fail(test, name, site, literal("path too long"));
        return;
    }
    Result<os::File> opened = os::open(path.value, os::OpenMode::read);
    if (opened.status == Status::missing) {
        fail(test, name, site, literal("missing"));
        return;
    }
    if (opened.status != Status::ok) {
        fail_status(test, name, site, literal("cannot open"), opened.status);
        return;
    }
    os::File file = opened.value;
    Result<u64> size = os::size(file);
    if (size.status != Status::ok) {
        Status closed = os::close(file);
        static_cast<void>(closed);
        fail_status(test, name, site, literal("read error"), size.status);
        return;
    }
    if (size.value > golden_limit) {
        Status closed = os::close(file);
        static_cast<void>(closed);
        NoteStorage storage = {};
        Writer writer = begin_note(storage, name);
        writer.unsigned_decimal(size.value);
        writer.bytes(literal(" bytes, above the limit of "));
        writer.unsigned_decimal(golden_limit);
        record_failure(test, site, writer);
        return;
    }
    usize length = static_cast<usize>(size.value);
    Result<Arena> created = arena_create(maximum(length, static_cast<usize>(1)));
    if (created.status != Status::ok) {
        Status closed = os::close(file);
        static_cast<void>(closed);
        fail_status(test, name, site, literal("no storage"), created.status);
        return;
    }
    Arena arena = created.value;
    MutableBytes golden = {arena.take(length, 1), length};
    Status read = read_whole(file, golden);
    Status closed = os::close(file);
    static_cast<void>(closed);  // read-only: nothing is lost
    if (read != Status::ok) {
        arena.destroy();
        fail_status(test, name, site, literal("read error"), read);
        return;
    }
    Bytes expected = golden;
    if (equal(expected, actual)) {
        arena.destroy();
        check(test, true, site);
        return;
    }
    usize offset = first_difference(expected, actual);
    NoteStorage storage = {};
    Writer writer = begin_note(storage, name);
    writer.bytes(literal("first difference at byte "));
    writer.unsigned_decimal(offset);
    writer.bytes(literal(", golden "));
    writer.unsigned_decimal(expected.count);
    writer.bytes(literal(" bytes, actual "));
    writer.unsigned_decimal(actual.count);
    writer.bytes(literal(" bytes"));
    arena.destroy();
    record_failure(test, site, writer);
}

// The value of environment variable `variable` in `storage`: empty when
// unset or set to the empty string; a failure (recorded) when unreadable or
// longer than a path.
[[nodiscard]] Result<Bytes> read_directory(Test& test, Bytes name, Site site, Bytes variable, PathStorage& storage) {
    MutableBytes into = {storage.bytes, sizeof(storage.bytes)};
    Result<usize> read = os::environment(variable, into);
    if (read.status == Status::missing) {
        Bytes empty = {storage.bytes, 0};
        return success(empty);
    }
    if (read.status != Status::ok) {
        NoteStorage note_storage = {};
        Writer writer = begin_note(note_storage, name);
        writer.bytes(literal("cannot read "));
        writer.bytes(variable);
        writer.bytes(literal(" ("));
        writer.bytes(status_name(read.status));
        writer.bytes(literal(")"));
        record_failure(test, site, writer);
        return failure<Bytes>(read.status);
    }
    Bytes value = {storage.bytes, read.value};
    return success(value);
}

} // namespace

void check_golden_at(Test& test, Bytes data_directory, Bytes regenerate_directory, Bytes name, Bytes actual, Site site) {
    if (!valid_name(name)) {
        fail(test, name, site, literal("invalid name"));
        return;
    }
    if (regenerate_directory.count != 0) {
        regenerate(test, regenerate_directory, name, actual, site);
        return;
    }
    if (data_directory.count == 0) {
        fail(test, name, site, literal("MIR_TEST_DATA is not set"));
        return;
    }
    compare(test, data_directory, name, actual, site);
}

void check_golden(Test& test, Bytes name, Bytes actual, Site site) {
    if (!valid_name(name)) {
        fail(test, name, site, literal("invalid name"));
        return;
    }
    PathStorage regenerate_storage = {};
    Result<Bytes> regenerate_directory = read_directory(test, name, site, literal("MIR_TEST_REGENERATE"), regenerate_storage);
    if (regenerate_directory.status != Status::ok) {
        return;
    }
    Bytes data_directory = {nullptr, 0};
    PathStorage data_storage = {};
    if (regenerate_directory.value.count == 0) {
        Result<Bytes> read = read_directory(test, name, site, literal("MIR_TEST_DATA"), data_storage);
        if (read.status != Status::ok) {
            return;
        }
        data_directory = read.value;
    }
    check_golden_at(test, data_directory, regenerate_directory.value, name, actual, site);
}

} // namespace mir::core
