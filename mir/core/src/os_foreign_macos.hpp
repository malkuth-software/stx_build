#pragma once

// Included only by os_foreign_posix.hpp, after the opaque records: the C
// types libSystem declares where they differ from glibc, and the libSystem
// entry points only macOS uses (macOS 10.15 or later).
//
// The stat and directory functions are bound by the names that fill the
// 64-bit-inode layouts the facts describe: on x86-64 those are the
// `$INODE64` symbols (the plain x86-64 names keep the 32-bit-inode layouts of
// Mac OS X 10.4, whose st_ino cannot hold an APFS file number), on AArch64
// the plain names, which have only the 64-bit-inode form. The `$` in an
// identifier is the compiler extension that Clang and GCC enable by default.

namespace mir::core::os::foreign {

using FileOffset = long long;    // off_t: __darwin_off_t, __int64_t, long long
using FileMode = unsigned short; // mode_t: __darwin_mode_t, __uint16_t
using SignedSize = long;         // ssize_t: __darwin_ssize_t, long
using ProcessId = int;           // pid_t: __darwin_pid_t, __int32_t

// pthread_t: struct _opaque_pthread_t*.
struct PthreadOpaque;
using ThreadId = PthreadOpaque*;

// clockid_t: an anonymous enumeration of non-negative enumerators, whose
// compatible integer type is unsigned int.
using ClockId = unsigned int;

// DIR, never looked inside.
struct DirectoryStream;

struct StatRecord {
    alignas(os_facts::align_stat) u8 bytes[os_facts::size_stat];
};

struct DirectoryRecord {
    alignas(os_facts::align_dirent) u8 bytes[os_facts::size_dirent];
};

extern "C" {

// <sys/errno.h>: the address of the calling thread's errno.
int* __error();

// <fcntl.h>. Variadic as declared; F_FULLFSYNC takes no third argument and
// F_SETFD an int.
int fcntl(int descriptor, int command, ...);

// <unistd.h>
int pipe(int descriptors[2]);

// <sys/stat.h> and <dirent.h>, by architecture (see above).
#if defined(__x86_64__)
int lstat$INODE64(const char* path, StatRecord* record);
DirectoryStream* opendir$INODE64(const char* path);
DirectoryRecord* readdir$INODE64(DirectoryStream* stream);
#else
int lstat(const char* path, StatRecord* record);
DirectoryStream* opendir(const char* path);
DirectoryRecord* readdir(DirectoryStream* stream);
#endif
int closedir(DirectoryStream* stream);

// <sys/sysctl.h>
int sysctlbyname(const char* name, void* old_value, usize* old_length, void* new_value, usize new_length);

// <time.h>: returns __uint64_t, unsigned long long.
unsigned long long clock_gettime_nsec_np(ClockId clock);

// <spawn.h>
int posix_spawn_file_actions_addinherit_np(SpawnFileActions* actions, int descriptor);

} // extern "C"

// The 64-bit-inode entry points under one name on both architectures.
[[nodiscard]] inline int stat_link(const char* path, StatRecord* record) {
#if defined(__x86_64__)
    return lstat$INODE64(path, record);
#else
    return lstat(path, record);
#endif
}

[[nodiscard]] inline DirectoryStream* directory_open(const char* path) {
#if defined(__x86_64__)
    return opendir$INODE64(path);
#else
    return opendir(path);
#endif
}

[[nodiscard]] inline DirectoryRecord* directory_read(DirectoryStream* stream) {
#if defined(__x86_64__)
    return readdir$INODE64(stream);
#else
    return readdir(stream);
#endif
}

} // namespace mir::core::os::foreign
