#pragma once

// Private to the Linux and macOS os sources: the C library entry points
// Linux and macOS share, the opaque C records they take, and the internal
// helpers the shared body (os_posix_body.hpp) and each system's body call in
// one another. Included only by os_foreign_linux.hpp and os_foreign_macos.hpp,
// after the target's facts header and the system's C type aliases
// (FileOffset, FileMode, SignedSize, ProcessId, ThreadId, ClockId); nothing
// here selects a system.
//
// Every foreign declaration copies the parameter and return types of the
// vendor's declaration in the header named beside it, written with Core's
// types. Functions the vendor declares variadic are declared variadic. No
// vendor header is included. The opaque records are byte records of the
// observed size and alignment; MIR never reads inside them. Link names are
// the C names (glibc and libSystem give these functions no label of their
// own), except the macOS stat family, whose labels os_foreign_macos_<arch>.hpp
// states; the facts record every link name (link_<name>).

namespace mir::core::os::foreign {

// ---- Opaque records ------------------------------------------------------

struct PthreadAttr {
    alignas(os_facts::align_pthread_attr_t) u8 bytes[os_facts::size_pthread_attr_t];
};

struct PthreadMutex {
    alignas(os_facts::align_pthread_mutex_t) u8 bytes[os_facts::size_pthread_mutex_t];
};

struct PthreadCond {
    alignas(os_facts::align_pthread_cond_t) u8 bytes[os_facts::size_pthread_cond_t];
};

// pthread_mutexattr_t and pthread_condattr_t: never defined, because MIR
// passes only null attribute pointers.
struct PthreadMutexAttr;
struct PthreadCondAttr;

struct SpawnFileActions {
    alignas(os_facts::align_posix_spawn_file_actions_t) u8 bytes[os_facts::size_posix_spawn_file_actions_t];
};

struct SpawnAttributes {
    alignas(os_facts::align_posix_spawnattr_t) u8 bytes[os_facts::size_posix_spawnattr_t];
};

struct SignalSet {
    alignas(os_facts::align_sigset_t) u8 bytes[os_facts::size_sigset_t];
};

struct Timespec {
    alignas(os_facts::align_timespec) u8 bytes[os_facts::size_timespec];
};

// void (*)(int), the type of a signal disposition.
using SignalHandler = void (*)(int);

// pthread_create's start routine.
using ThreadRoutine = void* (*)(void*);

extern "C" {

// <fcntl.h>. Variadic as declared: the third argument (a mode_t, promoted to
// int) is read only with O_CREAT. On Apple AArch64 variadic arguments travel
// on the stack, so the declaration must stay variadic.
int open(const char* path, int flags, ...);
// <fcntl.h>. Variadic as declared; F_DUPFD_CLOEXEC and F_SETFD take an int,
// F_FULLFSYNC nothing.
int fcntl(int descriptor, int command, ...);

// <unistd.h>
int close(int descriptor);
SignedSize read(int descriptor, void* buffer, usize count);
SignedSize write(int descriptor, const void* buffer, usize count);
SignedSize pread(int descriptor, void* buffer, usize count, FileOffset offset);
SignedSize pwrite(int descriptor, const void* buffer, usize count, FileOffset offset);
FileOffset lseek(int descriptor, FileOffset offset, int whence);
int fsync(int descriptor);
int ftruncate(int descriptor, FileOffset length);
long sysconf(int name);
char* getcwd(char* buffer, usize size);
int access(const char* path, int mode);
ProcessId getpid();

// <stdio.h>
int rename(const char* from, const char* to);
int remove(const char* path);

// <sys/stat.h>
int mkdir(const char* path, FileMode mode);

// <sys/mman.h>
void* mmap(void* address, usize length, int protection, int flags, int descriptor, FileOffset offset);
int mprotect(void* address, usize length, int protection);
int munmap(void* address, usize length);
int madvise(void* address, usize length, int advice);
int msync(void* address, usize length, int flags);

// <sys/file.h>
int flock(int descriptor, int operation);

// <pthread.h>
int pthread_attr_init(PthreadAttr* attributes);
int pthread_attr_setstacksize(PthreadAttr* attributes, usize stack_size);
int pthread_attr_destroy(PthreadAttr* attributes);
int pthread_create(ThreadId* thread, const PthreadAttr* attributes, ThreadRoutine routine, void* argument);
int pthread_join(ThreadId thread, void** result);
int pthread_mutex_init(PthreadMutex* mutex, const PthreadMutexAttr* attributes);
int pthread_mutex_destroy(PthreadMutex* mutex);
int pthread_mutex_lock(PthreadMutex* mutex);
int pthread_mutex_unlock(PthreadMutex* mutex);
int pthread_cond_init(PthreadCond* condition, const PthreadCondAttr* attributes);
int pthread_cond_destroy(PthreadCond* condition);
int pthread_cond_wait(PthreadCond* condition, PthreadMutex* mutex);
int pthread_cond_signal(PthreadCond* condition);

// <spawn.h>. The _np functions: glibc 2.29 and macOS 10.15.
int posix_spawn(ProcessId* process, const char* path, const SpawnFileActions* actions, const SpawnAttributes* attributes, char* const* arguments, char* const* environment);
int posix_spawn_file_actions_init(SpawnFileActions* actions);
int posix_spawn_file_actions_destroy(SpawnFileActions* actions);
int posix_spawn_file_actions_adddup2(SpawnFileActions* actions, int descriptor, int target);
int posix_spawn_file_actions_addchdir_np(SpawnFileActions* actions, const char* path);
int posix_spawnattr_init(SpawnAttributes* attributes);
int posix_spawnattr_destroy(SpawnAttributes* attributes);
int posix_spawnattr_setflags(SpawnAttributes* attributes, short flags);
int posix_spawnattr_setsigdefault(SpawnAttributes* attributes, const SignalSet* signals);

// <signal.h>
int sigemptyset(SignalSet* signals);
int sigaddset(SignalSet* signals, int signal_number);
SignalHandler signal(int signal_number, SignalHandler handler);
int kill(ProcessId process, int signal_number);

// <sys/wait.h>
ProcessId waitpid(ProcessId process, int* status, int options);

// <stdlib.h>
char* getenv(const char* name);
[[noreturn]] void exit(int status);

} // extern "C"

} // namespace mir::core::os::foreign

namespace mir::core::os::posix {

// ---- Defined by os_linux_body.hpp and os_macos_body.hpp ------------------

// The calling thread's errno (__errno_location or __error).
[[nodiscard]] int last_error();

// fsync on Linux; F_FULLFSYNC, falling back to fsync, on macOS. EINTR is
// retried.
[[nodiscard]] Status sync_descriptor(int descriptor);

// A pipe whose two ends are both close-on-exec: ends[0] reads, ends[1]
// writes. On failure no descriptor stays open.
[[nodiscard]] Status make_pipe(int (&ends)[2]);

// The posix_spawnattr flags every spawn sets: POSIX_SPAWN_SETSIGDEF, and on
// macOS POSIX_SPAWN_CLOEXEC_DEFAULT.
[[nodiscard]] int spawn_flags();

// The file action that keeps descriptor `target` (0, 1 or 2) inherited by
// the child: none on Linux (returns 0), posix_spawn_file_actions_addinherit_np
// on macOS, where POSIX_SPAWN_CLOEXEC_DEFAULT closes every descriptor not
// named. Returns posix_spawn's error convention.
[[nodiscard]] int spawn_inherit(foreign::SpawnFileActions* actions, int target);

// Returns the backing of [address, address + bytes), page multiples inside a
// task stack's usable part, leaving it readable and writable and reading zero
// when next touched: madvise(MADV_DONTNEED) on Linux, an mmap(MAP_FIXED) of
// fresh anonymous pages on macOS.
[[nodiscard]] Status discard_pages(u8* address, usize bytes);

// ---- Defined by os_posix_body.hpp ----------------------------------------

// The one translation of an errno value to a Status on Linux and macOS (the
// values differ by system; the table text is shared). EINTR never reaches it.
[[nodiscard]] Status status_from_error(int error);

// A path as the C library takes it: the bytes and one terminator.
struct CPath {
    char text[path_limit];
};

// `limit` if path.count >= path_limit, `invalid` if the path holds a zero
// byte (it would end the C string early), before any system call; `out` is
// unspecified on failure.
[[nodiscard]] Status c_path(Bytes path, CPath& out);

// The state of one directory listing being collected: names are packed into
// the caller's storage while they fit, and `required` counts every name seen
// so a `limit` result reports the exact storage needed.
struct ListingFill {
    ListingStorage storage;
    ListingCounts required;
    bool overflowed;
};

[[nodiscard]] ListingFill listing_begin(ListingStorage storage);

// Adds one entry name (borrowed for the call only); "." and ".." are skipped.
void listing_add(ListingFill& fill, Bytes name);

// `limit` with the required counts if any name did not fit; otherwise sorts
// the names in ascending byte order and returns the counts.
[[nodiscard]] Result<ListingCounts> listing_finish(ListingFill& fill);

// Copies `text` (a C string of `length` bytes) into `storage`: the length,
// or `limit` with the length when the storage is shorter.
[[nodiscard]] Result<usize> copy_out(const char* text, usize length, MutableBytes storage);

// A field of a C record at a byte offset, copied: the record's own type is
// never named, so no aliasing rule is involved.
template <typename T>
[[nodiscard]] inline T load_field(const u8* record, usize offset) {
    T value = {};
    __builtin_memcpy(&value, record + offset, sizeof(T));
    return value;
}

// True when the two zero-terminated strings are equal; for the static checks
// that a declaration's link label is the one the facts recorded.
[[nodiscard]] constexpr bool same_text(const char* a, const char* b) {
    usize i = 0;
    while (a[i] != 0 && a[i] == b[i]) {
        i = i + 1;
    }
    return a[i] == b[i];
}

} // namespace mir::core::os::posix
