#pragma once

// Private to os_linux_x86_64.cpp and os_linux_aarch64.cpp, which include the
// target's facts header first: the C types glibc declares where they differ
// from libSystem, then the shared POSIX declarations, then the glibc entry
// points only Linux uses. Types are those of glibc 2.29 or later on LP64
// (x86-64 and AArch64), where the 64-bit file-offset functions are the
// default names. Symbols are bound by their default version, by name; the
// facts record each link name (equal to the C name on Linux).

#include "mir/core/os.hpp"

namespace mir::core::os::foreign {

using FileOffset = long;        // off_t: __off_t, long int (bits/types.h)
using FileMode = unsigned int;  // mode_t: __mode_t, unsigned int
using SignedSize = long;        // ssize_t: __ssize_t, long int
using ProcessId = int;          // pid_t: __pid_t, int
using ThreadId = unsigned long; // pthread_t: unsigned long int (bits/pthreadtypes.h)
using ClockId = int;            // clockid_t: __clockid_t, int

} // namespace mir::core::os::foreign

#include "os_foreign_posix.hpp"

namespace mir::core::os::foreign {

extern "C" {

// <unistd.h>. Variadic as declared; every argument is passed as `long`, the
// width the kernel's system-call registers carry.
long syscall(long number, ...);

// <unistd.h>, glibc 2.9.
int pipe2(int descriptors[2], int flags);

// <unistd.h>
SignedSize readlink(const char* path, char* buffer, usize size);

// <errno.h> (bits/errno.h): the address of the calling thread's errno.
int* __errno_location();

// <time.h>
int clock_gettime(ClockId clock, Timespec* time);

} // extern "C"

static_assert(posix::same_text(os_facts::errno_expression, "(*__errno_location ())"), "errno is glibc's __errno_location");

} // namespace mir::core::os::foreign
