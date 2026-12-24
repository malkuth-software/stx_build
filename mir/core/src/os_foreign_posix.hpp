#pragma once

// Private to os_posix.cpp, os_linux.cpp and os_macos.cpp: the facts of the
// system being compiled for, the C library entry points Linux and macOS
// share, and the internal helpers those three sources call in one another.
// Every foreign declaration copies the parameter and return types of the
// vendor's declaration in the header named beside it, written with Core's
// types; the C types that differ between glibc and libSystem (off_t, mode_t,
// pthread_t, clockid_t) are aliased in os_foreign_linux.hpp and
// os_foreign_macos.hpp. No vendor header is included. The opaque C records
// (pthread_mutex_t and the like) are byte records of the observed size and
// alignment; MIR never reads inside them.
//
// The predefined system and architecture macros are tested here and in the
// os sources only: this is the boundary at which MIR admits them.

#include "mir/core/os.hpp"

#if defined(__linux__) && defined(__x86_64__)
#include "mir/core/os_facts_linux_x86_64.hpp"
#elif defined(__linux__) && defined(__aarch64__)
#include "mir/core/os_facts_linux_aarch64.hpp"
#elif defined(__APPLE__) && defined(__x86_64__)
#include "mir/core/os_facts_macos_x86_64.hpp"
#elif defined(__APPLE__) && defined(__aarch64__)
#include "mir/core/os_facts_macos_aarch64.hpp"
#else
#error "os_posix.cpp is compiled for Linux and macOS on x86-64 and AArch64 only"
#endif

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

} // namespace mir::core::os::foreign

#if defined(__linux__)
#include "os_foreign_linux.hpp"
#else
#include "os_foreign_macos.hpp"
#endif

namespace mir::core::os::foreign {

// void (*)(int), the type of a signal disposition.
using SignalHandler = void (*)(int);

// pthread_create's start routine.
using ThreadRoutine = void* (*)(void*);

extern "C" {

// <fcntl.h>. Variadic as declared: the third argument (a mode_t, promoted to
// int) is read only with O_CREAT. On Apple AArch64 variadic arguments travel
// on the stack, so the declaration must stay variadic.
int open(const char* path, int flags, ...);

// <unistd.h>
int close(int descriptor);
SignedSize read(int descriptor, void* buffer, usize count);
SignedSize write(int descriptor, const void* buffer, usize count);
SignedSize pread(int descriptor, void* buffer, usize count, FileOffset offset);
SignedSize pwrite(int descriptor, const void* buffer, usize count, FileOffset offset);
FileOffset lseek(int descriptor, FileOffset offset, int whence);
int fsync(int descriptor);
long sysconf(int name);
char* getcwd(char* buffer, usize size);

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

// ---- Defined by os_linux.cpp and os_macos.cpp ----------------------------

// The calling thread's errno (__errno_location or __error).
[[nodiscard]] int last_error();

// fsync on Linux; F_FULLFSYNC, falling back to fsync, on macOS. EINTR is
// retried.
[[nodiscard]] Status sync_descriptor(int descriptor);

// A pipe whose two ends are both close-on-exec: ends[0] reads, ends[1]
// writes. On failure no descriptor stays open.
[[nodiscard]] Status make_pipe(int (&ends)[2]);

// ---- Defined by os_posix.cpp ---------------------------------------------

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

// A field of a C record at a byte offset, copied: the record's own type is
// never named, so no aliasing rule is involved.
template <typename T>
[[nodiscard]] inline T load_field(const u8* record, usize offset) {
    T value = {};
    __builtin_memcpy(&value, record + offset, sizeof(T));
    return value;
}

} // namespace mir::core::os::posix
