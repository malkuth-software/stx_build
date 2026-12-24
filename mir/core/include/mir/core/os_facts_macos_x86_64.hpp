#pragma once

// The facts of one operating-system interface, printed by
// mir/core/tools/observe_os.c. Regenerate on the system described; do
// not edit.
//
// System: macOS, x86-64 (x86_64-apple-macos)
// Version: written by hand from the macOS 15 SDK headers (sys/fcntl.h, sys/stat.h, sys/dirent.h, sys/mman.h, sys/file.h, sys/wait.h, sys/signal.h, sys/errno.h, spawn.h, time.h, unistd.h, i386/limits.h, sys/_pthread/_pthread_types.h) and Apple's man pages; replace with observed output
// Compiler: none (written by hand)
// Date: 2026-12-23

#include "mir/core/base.hpp"

namespace mir::core::os_facts {

// Open flags

inline constexpr int o_rdonly = 0;
inline constexpr int o_rdwr = 2;
inline constexpr int o_creat = 512;
inline constexpr int o_excl = 2048;
inline constexpr int o_append = 8;
inline constexpr int o_cloexec = 16777216;
inline constexpr int o_directory = 1048576;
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
inline constexpr int map_anonymous = 4096;
inline constexpr int map_noreserve = 64;
inline constexpr int madv_dontneed = 4;
inline constexpr uptr map_failed = 0xffffffffffffffff;
inline constexpr int sc_pagesize = 29;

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
inline constexpr int eagain = 35;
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
inline constexpr int ewouldblock = 35;
inline constexpr int enametoolong = 63;
inline constexpr int enosys = 78;
inline constexpr int enotempty = 66;
inline constexpr int eloop = 62;
inline constexpr int edquot = 69;
inline constexpr int eoverflow = 84;
inline constexpr int enotsup = 45;
inline constexpr int eopnotsupp = 102;

// Thread, lock and spawn records

inline constexpr usize size_pthread_t = 8;
inline constexpr usize align_pthread_t = 8;
inline constexpr usize size_pthread_attr_t = 64;
inline constexpr usize align_pthread_attr_t = 8;
inline constexpr usize size_pthread_mutex_t = 64;
inline constexpr usize align_pthread_mutex_t = 8;
inline constexpr usize size_pthread_cond_t = 48;
inline constexpr usize align_pthread_cond_t = 8;
inline constexpr usize size_posix_spawn_file_actions_t = 8;
inline constexpr usize align_posix_spawn_file_actions_t = 8;
inline constexpr usize size_posix_spawnattr_t = 8;
inline constexpr usize align_posix_spawnattr_t = 8;
inline constexpr usize size_sigset_t = 4;
inline constexpr usize align_sigset_t = 4;
inline constexpr usize pthread_stack_min = 8192;

// Time

inline constexpr usize size_timespec = 16;
inline constexpr usize align_timespec = 8;
inline constexpr usize offset_timespec_tv_sec = 0;
inline constexpr usize offset_timespec_tv_nsec = 8;
inline constexpr usize size_timespec_tv_sec = 8;
inline constexpr usize size_timespec_tv_nsec = 8;

// macOS files

inline constexpr int f_setfd = 2;
inline constexpr int fd_cloexec = 1;
inline constexpr int f_fullfsync = 51;

// macOS struct stat (64-bit inode)

inline constexpr usize size_stat = 144;
inline constexpr usize align_stat = 8;
inline constexpr usize offset_stat_st_dev = 0;
inline constexpr usize offset_stat_st_mode = 4;
inline constexpr usize offset_stat_st_ino = 8;
inline constexpr usize offset_stat_st_mtimespec = 48;
inline constexpr usize offset_stat_st_ctimespec = 64;
inline constexpr usize offset_stat_st_size = 96;
inline constexpr usize size_stat_st_dev = 4;
inline constexpr usize size_stat_st_mode = 2;
inline constexpr usize size_stat_st_ino = 8;
inline constexpr usize size_stat_st_size = 8;

// macOS struct dirent (64-bit inode)

inline constexpr usize size_dirent = 1048;
inline constexpr usize align_dirent = 8;
inline constexpr usize offset_dirent_d_namlen = 18;
inline constexpr usize offset_dirent_d_name = 21;
inline constexpr usize size_dirent_d_namlen = 2;
inline constexpr usize size_dirent_d_name = 1024;

// macOS processes and clock

inline constexpr int posix_spawn_cloexec_default = 16384;
inline constexpr int clock_uptime_raw = 8;

} // namespace mir::core::os_facts
