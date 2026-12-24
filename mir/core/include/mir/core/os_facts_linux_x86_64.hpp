#pragma once

// The facts of one operating-system interface, printed by
// mir/core/tools/observe_os.c. Regenerate on the system described; do
// not edit.
//
// System: Linux x86-64, build host kernel 7.0.0-48-generic, seed sysroot linux-x64 (GNU C Library (Ubuntu GLIBC 2.39-0ubuntu8.13) stable release version 2.39.)
// Version: glibc headers of the seed sysroot, Ubuntu 24.04
// Compiler: seed clang 23.1.7 gf2, seed identity dc7663c9
// Date: 2026-12-23

#include "mir/core/base.hpp"

namespace mir::core::os_facts {

// Open flags

inline constexpr int o_rdonly = 0;
inline constexpr int o_rdwr = 2;
inline constexpr int o_creat = 64;
inline constexpr int o_excl = 128;
inline constexpr int o_append = 1024;
inline constexpr int o_cloexec = 524288;
inline constexpr int o_directory = 65536;
inline constexpr int seek_end = 2;

// File type bits of a mode

inline constexpr u32 s_ifmt = 0xf000;
inline constexpr u32 s_ifreg = 0x8000;
inline constexpr u32 s_ifdir = 0x4000;
inline constexpr u32 s_iflnk = 0xa000;

// Address space

inline constexpr int prot_none = 0;
inline constexpr int prot_read = 1;
inline constexpr int prot_write = 2;
inline constexpr int map_private = 2;
inline constexpr int map_fixed = 16;
inline constexpr int map_anonymous = 32;
inline constexpr int map_noreserve = 16384;
inline constexpr int madv_dontneed = 4;
inline constexpr uptr map_failed = 0xffffffffffffffff;
inline constexpr int sc_pagesize = 30;

// Advisory locks

inline constexpr int lock_sh = 1;
inline constexpr int lock_ex = 2;
inline constexpr int lock_nb = 4;
inline constexpr int lock_un = 8;

// Signals and child processes

inline constexpr int sigkill = 9;
inline constexpr int sigpipe = 13;
inline constexpr uptr sig_ign = 0x1;
inline constexpr int posix_spawn_setsigdef = 4;
inline constexpr int wait_signal_mask = 127;
inline constexpr int wait_exit_shift = 8;
inline constexpr int wait_exit_mask = 255;

// Error numbers

inline constexpr int eperm = 1;
inline constexpr int enoent = 2;
inline constexpr int esrch = 3;
inline constexpr int eintr = 4;
inline constexpr int eio = 5;
inline constexpr int ebadf = 9;
inline constexpr int echild = 10;
inline constexpr int eagain = 11;
inline constexpr int enomem = 12;
inline constexpr int eacces = 13;
inline constexpr int ebusy = 16;
inline constexpr int eexist = 17;
inline constexpr int exdev = 18;
inline constexpr int enotdir = 20;
inline constexpr int eisdir = 21;
inline constexpr int einval = 22;
inline constexpr int enfile = 23;
inline constexpr int emfile = 24;
inline constexpr int etxtbsy = 26;
inline constexpr int efbig = 27;
inline constexpr int enospc = 28;
inline constexpr int espipe = 29;
inline constexpr int erofs = 30;
inline constexpr int emlink = 31;
inline constexpr int epipe = 32;
inline constexpr int erange = 34;
inline constexpr int ewouldblock = 11;
inline constexpr int enametoolong = 36;
inline constexpr int enosys = 38;
inline constexpr int enotempty = 39;
inline constexpr int eloop = 40;
inline constexpr int edquot = 122;
inline constexpr int eoverflow = 75;
inline constexpr int enotsup = 95;
inline constexpr int eopnotsupp = 95;

// Thread, lock and spawn records

inline constexpr usize size_pthread_t = 8;
inline constexpr usize align_pthread_t = 8;
inline constexpr usize size_pthread_attr_t = 56;
inline constexpr usize align_pthread_attr_t = 8;
inline constexpr usize size_pthread_mutex_t = 40;
inline constexpr usize align_pthread_mutex_t = 8;
inline constexpr usize size_pthread_cond_t = 48;
inline constexpr usize align_pthread_cond_t = 8;
inline constexpr usize size_posix_spawn_file_actions_t = 80;
inline constexpr usize align_posix_spawn_file_actions_t = 8;
inline constexpr usize size_posix_spawnattr_t = 336;
inline constexpr usize align_posix_spawnattr_t = 8;
inline constexpr usize size_sigset_t = 128;
inline constexpr usize align_sigset_t = 8;
inline constexpr usize pthread_stack_min = 16384;

// Time

inline constexpr usize size_timespec = 16;
inline constexpr usize align_timespec = 8;
inline constexpr usize offset_timespec_tv_sec = 0;
inline constexpr usize offset_timespec_tv_nsec = 8;
inline constexpr usize size_timespec_tv_sec = 8;
inline constexpr usize size_timespec_tv_nsec = 8;

// Linux system calls, made through libc's syscall

inline constexpr long sys_statx = 332;
inline constexpr long sys_getdents64 = 217;
inline constexpr long sys_sched_getaffinity = 204;

// Linux statx

inline constexpr int at_fdcwd = -100;
inline constexpr int at_symlink_nofollow = 256;
inline constexpr u32 statx_type = 0x1;
inline constexpr u32 statx_mode = 0x2;
inline constexpr u32 statx_mtime = 0x40;
inline constexpr u32 statx_ctime = 0x80;
inline constexpr u32 statx_ino = 0x100;
inline constexpr u32 statx_size = 0x200;
inline constexpr usize size_statx = 256;
inline constexpr usize align_statx = 8;
inline constexpr usize offset_statx_stx_mask = 0;
inline constexpr usize offset_statx_stx_mode = 28;
inline constexpr usize offset_statx_stx_ino = 32;
inline constexpr usize offset_statx_stx_size = 40;
inline constexpr usize offset_statx_stx_mtime = 112;
inline constexpr usize offset_statx_stx_ctime = 96;
inline constexpr usize offset_statx_stx_dev_major = 136;
inline constexpr usize offset_statx_stx_dev_minor = 140;
inline constexpr usize size_statx_stx_mask = 4;
inline constexpr usize size_statx_stx_mode = 2;
inline constexpr usize size_statx_stx_ino = 8;
inline constexpr usize size_statx_stx_size = 8;
inline constexpr usize size_statx_stx_dev_major = 4;
inline constexpr usize size_statx_stx_dev_minor = 4;
inline constexpr usize size_statx_timestamp = 16;
inline constexpr usize offset_statx_timestamp_tv_sec = 0;
inline constexpr usize offset_statx_timestamp_tv_nsec = 8;
inline constexpr usize size_statx_timestamp_tv_sec = 8;
inline constexpr usize size_statx_timestamp_tv_nsec = 4;

// Linux directory entries (struct linux_dirent64)

inline constexpr usize offset_linux_dirent64_d_reclen = 16;
inline constexpr usize offset_linux_dirent64_d_name = 19;
inline constexpr usize size_linux_dirent64_d_reclen = 2;

// Linux clock

inline constexpr int clock_monotonic = 1;

} // namespace mir::core::os_facts
