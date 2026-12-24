#pragma once

// MIR.Core module 2, `os`: the complete interface between MIR and an
// operating system, the only place in MIR that calls one. Implemented three
// times (src/os_linux.cpp, src/os_macos.cpp, src/os_windows.cpp), each binding
// the system's functions by name through declarations written in this
// program; no vendor header is included anywhere. Constants, structure sizes
// and offsets come from the generated os_facts_<os>_<arch>.hpp files.
//
// Paths are UTF-8 byte strings without a terminator, at most `path_limit - 1`
// bytes; a longer path is refused with `limit` before any system call, and a
// path holding a zero byte is refused with `invalid`, after the length check.
// Every call that the system may interrupt is retried inside the boundary. A
// function returning Status or Result leaves no system state changed on
// failure unless its comment says otherwise.

#include "mir/core/base.hpp"

namespace mir::core::os {

inline constexpr usize path_limit = 4096;

// ---- Address space -------------------------------------------------------

// Reserves `bytes` (a multiple of page_bytes()) of address space with no
// access and no backing. `limit` when the system has no such range.
[[nodiscard]] Result<u8*> reserve(usize bytes);

// Makes [address, address + bytes) of a reservation readable and writable;
// pages read as zero on first commit. Address and size are page multiples.
// `limit` when the system cannot back the range; nothing is committed then.
[[nodiscard]] Status commit(u8* address, usize bytes);

// Returns the backing of a committed range to the system; the range stays
// reserved and reads as zero after a later commit.
[[nodiscard]] Status decommit(u8* address, usize bytes);

// Releases a whole reservation made by `reserve`, with its original size.
[[nodiscard]] Status release(u8* address, usize bytes);

// The commit granularity: 4096 on x86-64 Linux and Windows, 16384 on Apple
// AArch64. Constant for the life of the process.
[[nodiscard]] usize page_bytes();

// The granularity of a reservation's base and size: 65536 on Windows, page_bytes() elsewhere.
[[nodiscard]] usize reserve_granularity();

// ---- Task stacks ---------------------------------------------------------

// A stack for a context of its own (`context`), one mechanism on every system
// (amendment core-7): `guard_bytes` (one page) at the bottom are never
// accessible, so an overflow faults; above them [low, high) is the usable
// stack, whose pages are backed as they are first touched and returned by
// stack_trim. POSIX: the usable part is mapped read-write without
// reservation of backing (MAP_NORESERVE) above a PROT_NONE guard. Windows:
// the range is reserved, the top page committed, and a PAGE_GUARD page below
// it, so that the kernel grows the stack as it is touched once the thread
// block's StackBase, StackLimit and DeallocationStack describe this stack,
// which the context switch arranges. Owned by whoever created it.
struct Stack {
    u8* reservation;   // the lowest address of the whole range, guard included
    usize reserved;    // the whole range's bytes
    u8* low;           // reservation + guard_bytes
    u8* high;          // one past the highest usable byte; 16-aligned
    usize guard_bytes;
};

// `usable_bytes` rounded up to the reservation granularity. `limit` when the system has no room.
[[nodiscard]] Result<Stack> stack_reserve(usize usable_bytes);

// Returns to the system the backing of every page of the usable part below
// the top `keep_bytes` (rounded up to a page), and re-establishes the guard on
// Windows. The stack must not be running (the context is suspended).
[[nodiscard]] Status stack_trim(Stack& stack, usize keep_bytes);

// Releases the whole range and empties `stack`, whatever the result.
Status stack_release(Stack& stack);

// ---- Files ---------------------------------------------------------------

// An open file, pipe end or directory handle: a file descriptor on Linux and
// macOS, a HANDLE on Windows. `handle == file_closed` is the closed state;
// every operation on a closed File returns `invalid` without a system call.
struct File {
    isize handle;
};

inline constexpr isize file_closed = -1;

[[nodiscard]] constexpr File closed_file() {
    File file = {file_closed};
    return file;
}

enum class OpenMode : u8 {
    read,       // an existing file, read only; `missing` if absent
    create_new, // a new file, read and write; `exists` if present
    append,     // created if absent; every write goes to the end
    read_write, // created if absent, never truncated; read and write
};

// Created files get permissions 0666 masked by the process's umask on Linux
// and macOS, and the default security descriptor on Windows. Handles are not
// inherited by child processes.
[[nodiscard]] Result<File> open(Bytes path, OpenMode mode);

// Closes `file` and sets it to the closed state, whatever the result.
Status close(File& file);

// Reads up to `into.count` bytes at `offset`. Returns the count read, fewer
// only at the end of the file; 0 at or past the end.
[[nodiscard]] Result<usize> read_at(File file, u64 offset, MutableBytes into);

// Writes all of `bytes` at `offset`, extending the file as needed. On
// failure an unknown prefix may have been written.
[[nodiscard]] Status write_at(File file, u64 offset, Bytes bytes);

// Writes all of `bytes` at the end of a file opened with OpenMode::append.
[[nodiscard]] Status append(File file, Bytes bytes);

[[nodiscard]] Result<u64> size(File file);

// Returns only when the file's data and size are durable.
[[nodiscard]] Status sync(File file);

// Returns only when the directory's entries (creations, renames, removals)
// are durable. On Windows directory entries are durable with the file's own
// metadata and this opens the directory and flushes it.
[[nodiscard]] Status sync_directory(Bytes path);

// Atomically replaces `to` with `from`; `to` need not exist. Both paths must
// be on one volume (`unsupported` otherwise).
[[nodiscard]] Status rename_replace(Bytes from, Bytes to);

// Removes a file or an empty directory.
[[nodiscard]] Status remove(Bytes path);

// Creates one directory; `exists` if anything exists at `path`.
[[nodiscard]] Status make_directory(Bytes path);

enum class FileKind : u8 {
    file,
    directory,
    link,
    other,
};

// Stable while the file exists; may be reused after it is removed.
// Linux and macOS: device and inode. Windows: volume serial number and the
// 64-bit file index.
struct FileIdentity {
    u64 volume;
    u64 node;

    [[nodiscard]] bool operator==(FileIdentity other) const { return volume == other.volume && node == other.node; }
    [[nodiscard]] bool operator!=(FileIdentity other) const { return !(*this == other); }
};

// Times are nanoseconds since 1970-01-01T00:00:00Z. `changed_ns` is the
// status-change time (ctime) on Linux and macOS and the change time of
// FILE_BASIC_INFO on Windows. A link is described, not followed.
struct FileFacts {
    FileKind kind;
    u64 size;
    FileIdentity identity;
    i64 modified_ns;
    i64 changed_ns;
};

[[nodiscard]] Result<FileFacts> facts(Bytes path);

// Caller-supplied storage for a directory listing: name bytes are packed
// into `name_bytes` and each name is a span into it, in `names`.
struct ListingStorage {
    MutableBytes name_bytes;
    Span<Bytes> names;
};

struct ListingCounts {
    usize names;
    usize name_bytes;
};

// Fills `storage` with the names of the entries of `path`, excluding "." and
// "..", in ascending byte order, and returns their counts. On `limit` the
// value holds the counts required and the storage contents are unspecified;
// call again with storage that large.
[[nodiscard]] Result<ListingCounts> list_directory(Bytes path, ListingStorage storage);

// A read-only mapping of part of a file. `bytes` is the mapped view the
// caller asked for; `base` and `span` are the system's aligned mapping that
// `unmap` releases; `section` is the Windows mapping object (unused
// elsewhere). The view is valid until `unmap`, whatever happens to `file`.
struct Mapping {
    Bytes bytes;
    uptr base;
    usize span;
    isize section;
};

// Maps `length` bytes at `offset`, which need not be aligned. A zero length
// gives an empty mapping and makes no system call. `invalid` if the range
// exceeds the file.
[[nodiscard]] Result<Mapping> map_read(File file, u64 offset, usize length);

// Releases `mapping` and empties it, whatever the result.
Status unmap(Mapping& mapping);

// A shared, writable mapping of part of a file opened read_write: stores into
// `bytes` reach the file (amendment core-4, for MIR.Base's location
// directory). `base`, `span` and `section` as in Mapping. `invalid` if the
// range exceeds the file (resize first).
struct WritableMapping {
    MutableBytes bytes;
    uptr base;
    usize span;
    isize section;
};

[[nodiscard]] Result<WritableMapping> map_write(File file, u64 offset, usize length);

// Returns only when the stores into `mapping` are durable in the file.
[[nodiscard]] Status flush_mapping(const WritableMapping& mapping);

// Releases `mapping` and empties it, whatever the result; stores not yet
// flushed reach the file eventually but are not durable.
Status unmap(WritableMapping& mapping);

// Sets the file's size to `bytes`: zeros are appended on growth; on
// shrinking the tail is discarded. Mappings beyond the new end must be
// released first.
[[nodiscard]] Status resize(File file, u64 bytes);

enum class LockKind : u8 {
    shared,
    exclusive,
};

enum class LockWait : u8 {
    wait,     // block until granted
    try_only, // `busy` at once if held
};

// An advisory lock on the whole file, owned by the open handle, not by the
// process or thread: a second handle to the same file conflicts even within
// one process, and closing the handle releases it. It does not restrict
// reads or writes. Linux and macOS: flock. Windows: LockFileEx on the one
// byte at offset 2^64 - 2, which no read or write reaches.
[[nodiscard]] Status lock(File file, LockKind kind, LockWait wait);
[[nodiscard]] Status unlock(File file);

// ---- Threads -------------------------------------------------------------

using ThreadEntry = void (*)(void* context);

// A started thread; `handle == 0` once joined.
struct Thread {
    uptr handle;
};

// Starts a thread running entry(context) on a stack of `stack_bytes`
// (rounded up to a page multiple, at least 64 KiB). `limit` if the system
// cannot.
[[nodiscard]] Result<Thread> thread_start(ThreadEntry entry, void* context, usize stack_bytes);

// Waits for the thread to return and empties `thread`.
[[nodiscard]] Status thread_join(Thread& thread);

// The processors this process may run on, at least 1.
[[nodiscard]] u32 processor_count();

// The only blocking primitive of MIR: a token and a mutex and condition
// variable (an SRW lock and condition variable on Windows) stored in place.
// `park` returns when the token is set, consuming it, and may also return
// spuriously; `unpark` sets the token and wakes the parked thread, so an
// unpark before the park is not lost. A Parker is not movable once
// initialized; it is owned by the thread that parks on it.
struct Parker {
    alignas(16) u8 storage[192];
};

[[nodiscard]] Status parker_init(Parker& parker);
void parker_destroy(Parker& parker);
void park(Parker& parker);
void unpark(Parker& parker);

// ---- Time ----------------------------------------------------------------

// A monotonic clock in nanoseconds, for cost records only: no value derived
// from it may reach an output.
[[nodiscard]] u64 monotonic_ns();

// ---- Processes -----------------------------------------------------------

enum class StreamKind : u8 {
    inherit,             // the parent's own stream
    null,                // the null device
    pipe,                // a new pipe whose parent end is returned in Process
    file,                // `file`, which stays open in the parent
    merge_with_output,   // the error stream only: the same as the output stream
};

struct StreamSpec {
    StreamKind kind;
    File file;
};

// `program` is a path, never searched for. `arguments` follow it (argv[0] is
// `program`). `environment` is the child's complete environment as
// "NAME=value" entries; nothing is inherited. An empty `working_directory`
// keeps the parent's.
struct Command {
    Bytes program;
    Span<const Bytes> arguments;
    Span<const Bytes> environment;
    Bytes working_directory;
    StreamSpec input;
    StreamSpec output;
    StreamSpec error;
};

// A started child. `input`, `output` and `error` are the parent's pipe ends
// for streams given as StreamKind::pipe, closed otherwise; the parent closes
// them. `handle == 0` once waited for.
struct Process {
    uptr handle;
    i64 id;
    File input;
    File output;
    File error;
};

enum class ExitKind : u8 {
    code,   // returned or exited with `value`
    signal, // stopped by signal `value` (Linux and macOS only)
};

struct Exit {
    ExitKind kind;
    i32 value;
};

// Starts `command`. On failure no child exists and no pipe stays open.
[[nodiscard]] Result<Process> spawn(const Command& command);

// Waits for the child to end, closes its system handle and empties `process`
// (its pipe ends stay as they are).
[[nodiscard]] Result<Exit> wait(Process& process);

// Ends the child at once (SIGKILL; TerminateProcess with code 137).
[[nodiscard]] Status kill(const Process& process);

// Concurrency rule for children (amendment core-4): a pipe is read or written
// by one thread at a time, and a caller that captures several streams of a
// child gives each pipe its own helper thread (three per child at most), so
// that a child filling one pipe never blocks behind another. There is no
// multiplexed wait; the rule is the same on every system.
//
// Reads what is available from a pipe end, blocking until at least one byte
// or the end; 0 at the end.
[[nodiscard]] Result<usize> pipe_read(File pipe, MutableBytes into);

// Writes all of `bytes` to a pipe end.
[[nodiscard]] Status pipe_write(File pipe, Bytes bytes);

// ---- Process state -------------------------------------------------------

// Copies the value of environment variable `name` into `storage` and returns
// its length. `missing` if unset; on `limit` the value holds the length
// required.
[[nodiscard]] Result<usize> environment(Bytes name, MutableBytes storage);

// As `environment`, for the absolute current directory.
[[nodiscard]] Result<usize> current_directory(MutableBytes storage);

// As `environment`, for the absolute path of the running executable (Linux:
// /proc/self/exe; macOS: _NSGetExecutablePath, then made absolute; Windows:
// GetModuleFileNameW), so that a program can start itself in a child role.
[[nodiscard]] Result<usize> executable_path(MutableBytes storage);

// The identifier of the running process: unique among running processes on
// this machine, for naming per-process files. Never used in an output that
// must be deterministic.
[[nodiscard]] u64 process_id();

// Reads what is available from the standard input, blocking until at least
// one byte or the end; 0 at the end.
[[nodiscard]] Result<usize> read_in(MutableBytes into);

// Write all of `bytes` to the standard output and error streams.
[[nodiscard]] Status write_out(Bytes bytes);
[[nodiscard]] Status write_err(Bytes bytes);

[[noreturn]] void exit(i32 code);

} // namespace mir::core::os

// ---- Entry ---------------------------------------------------------------

// Defined by every MIR tool. Core defines each system's process entry point,
// decodes the arguments to UTF-8 (program name first) into storage that
// lives until the process ends, calls mir_main and exits with its result.
int mir_main(mir::core::Span<mir::core::Bytes> arguments);
