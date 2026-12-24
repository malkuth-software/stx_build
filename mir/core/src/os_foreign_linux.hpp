#pragma once

// Included only by os_foreign_posix.hpp, after the opaque records: the C
// types glibc declares where they differ from libSystem, and the glibc entry
// points only Linux uses. Types are those of glibc 2.29 or later on LP64
// (x86-64 and AArch64), where the 64-bit file-offset functions are the
// default names. Symbols are bound by their default version, by name.

namespace mir::core::os::foreign {

using FileOffset = long;        // off_t: __off_t, long int (bits/types.h)
using FileMode = unsigned int;  // mode_t: __mode_t, unsigned int
using SignedSize = long;        // ssize_t: __ssize_t, long int
using ProcessId = int;          // pid_t: __pid_t, int
using ThreadId = unsigned long; // pthread_t: unsigned long int (bits/pthreadtypes.h)
using ClockId = int;            // clockid_t: __clockid_t, int

extern "C" {

// <unistd.h>. Every argument is passed as `long`, the width the kernel's
// system-call registers carry.
long syscall(long number, ...);

// <unistd.h>, glibc 2.9.
int pipe2(int descriptors[2], int flags);

// <errno.h> (bits/errno.h): the address of the calling thread's errno.
int* __errno_location();

// <time.h>
int clock_gettime(ClockId clock, Timespec* time);

} // extern "C"

} // namespace mir::core::os::foreign
