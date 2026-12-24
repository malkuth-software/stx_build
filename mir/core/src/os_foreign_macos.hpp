#pragma once

// Private to os_macos_x86_64.cpp and os_macos_aarch64.cpp, which include the
// target's facts header first and os_foreign_macos_<arch>.hpp after this:
// the C types libSystem declares where they differ from glibc, then the
// shared POSIX declarations, then the libSystem entry points only macOS uses
// (macOS 10.15 or later). The stat and directory functions whose link names
// differ by architecture are declared in os_foreign_macos_<arch>.hpp.

#include "mir/core/os.hpp"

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

} // namespace mir::core::os::foreign

#include "os_foreign_posix.hpp"

namespace mir::core::os::foreign {

// DIR, never looked inside.
struct DirectoryStream;

// The 64-bit-inode struct stat and struct dirent of the facts.
struct StatRecord {
    alignas(os_facts::align_stat) u8 bytes[os_facts::size_stat];
};

struct DirectoryRecord {
    alignas(os_facts::align_dirent) u8 bytes[os_facts::size_dirent];
};

extern "C" {

// <sys/errno.h>: the address of the calling thread's errno.
int* __error();

// <unistd.h>
int pipe(int descriptors[2]);

// <dirent.h>
int closedir(DirectoryStream* stream);

// <sys/sysctl.h>
int sysctlbyname(const char* name, void* old_value, usize* old_length, void* new_value, usize new_length);

// <time.h>: returns __uint64_t, unsigned long long.
unsigned long long clock_gettime_nsec_np(ClockId clock);

// <spawn.h>
int posix_spawn_file_actions_addinherit_np(SpawnFileActions* actions, int descriptor);

// <mach-o/dyld.h>: the executable's path into `buffer`; -1 with the size
// needed in *size when it does not fit. uint32_t is unsigned int.
int _NSGetExecutablePath(char* buffer, unsigned int* size);

} // extern "C"

static_assert(posix::same_text(os_facts::errno_expression, "(*__error())"), "errno is libSystem's __error");

} // namespace mir::core::os::foreign
