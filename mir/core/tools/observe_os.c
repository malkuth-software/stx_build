/*
 * MIR.Core module 2, `os`: the observer of the operating-system facts.
 *
 * Compile this C program with the vendor's own compiler against the vendor's
 * own headers on the system it describes, run it there, and commit its
 * output as mir/core/include/mir/core/os_facts_<os>_<arch>.hpp:
 *
 *     observe_os "<system and architecture>" "<kernel or OS version>" \
 *                "<compiler and version>" "<date>" > os_facts_<os>_<arch>.hpp
 *
 * The output is a complete C++ header of `inline constexpr` values in
 * namespace mir::core::os_facts: every constant, structure size, alignment
 * and field offset that src/os_posix.cpp, src/os_linux.cpp, src/os_macos.cpp
 * and src/os_windows.cpp use. Those sources hard-code none of these values.
 * The four arguments become the header's leading record verbatim, so the
 * program reads no clock and no environment and its output is a function of
 * the system's headers and its arguments alone.
 *
 * Formats: `int`, `long` and `isize` values print in decimal; `u32` and
 * `uptr` values in hexadecimal; `usize` sizes, alignments and offsets in
 * decimal. Sections print in a fixed order; a system prints only its own.
 *
 * Namespace: the facts live in mir::core::os_facts, not mir::core::os::facts,
 * because os.hpp declares the function mir::core::os::facts and a namespace
 * of the same name in the same scope is ill-formed.
 */

#if defined(__linux__)
#define _GNU_SOURCE 1
#endif

#include <stddef.h>
#include <stdio.h>

#if defined(__linux__) || defined(__APPLE__)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

#if defined(__linux__)
#include <sys/syscall.h>
#endif

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN 1
#include <windows.h>
#endif

#define FIELD_SIZE(type, field) sizeof(((type*)0)->field)

static void print_section(const char* title) {
    printf("\n// %s\n\n", title);
}

static void print_int(const char* name, long long value) {
    printf("inline constexpr int %s = %lld;\n", name, value);
}

static void print_long(const char* name, long long value) {
    printf("inline constexpr long %s = %lld;\n", name, value);
}

#if defined(_WIN32)
static void print_isize(const char* name, long long value) {
    printf("inline constexpr isize %s = %lld;\n", name, value);
}
#endif

static void print_u32(const char* name, unsigned long long value) {
    printf("inline constexpr u32 %s = 0x%llx;\n", name, value);
}

static void print_uptr(const char* name, unsigned long long value) {
    printf("inline constexpr uptr %s = 0x%llx;\n", name, value);
}

static void print_usize(const char* name, unsigned long long value) {
    printf("inline constexpr usize %s = %llu;\n", name, value);
}

static void print_head(char** arguments) {
    printf("#pragma once\n");
    printf("\n");
    printf("// The facts of one operating-system interface, printed by\n");
    printf("// mir/core/tools/observe_os.c. Regenerate on the system described; do\n");
    printf("// not edit.\n");
    printf("//\n");
    printf("// System: %s\n", arguments[1]);
    printf("// Version: %s\n", arguments[2]);
    printf("// Compiler: %s\n", arguments[3]);
    printf("// Date: %s\n", arguments[4]);
    printf("\n");
    printf("#include \"mir/core/base.hpp\"\n");
    printf("\n");
    printf("namespace mir::core::os_facts {\n");
}

static void print_tail(void) {
    printf("\n} // namespace mir::core::os_facts\n");
}

#if defined(__linux__) || defined(__APPLE__)

/* The decoding of a waitpid status word, observed through the system's own
 * macros rather than assumed: the mask whose zero value means "exited" and
 * whose all-ones value means "stopped", and the shift and mask of the exit
 * code. */
static int observed_wait_exit_shift(void) {
    int shift = 0;
    while (shift < 31) {
        int probe = 1 << shift; /* an lvalue: macOS reads the word through its address */
        if (WEXITSTATUS(probe) == 1) {
            break;
        }
        shift = shift + 1;
    }
    return shift;
}

static int observed_wait_signal_mask(void) {
    int probe = 0xffff;
    return WTERMSIG(probe);
}

static int observed_wait_exit_mask(void) {
    int probe = 0x7fffffff;
    return WEXITSTATUS(probe);
}

static void print_posix(void) {
    print_section("Open flags");
    print_int("o_rdonly", O_RDONLY);
    print_int("o_rdwr", O_RDWR);
    print_int("o_creat", O_CREAT);
    print_int("o_excl", O_EXCL);
    print_int("o_append", O_APPEND);
    print_int("o_cloexec", O_CLOEXEC);
    print_int("o_directory", O_DIRECTORY);
    print_int("seek_end", SEEK_END);

    print_section("File type bits of a mode");
    print_u32("s_ifmt", S_IFMT);
    print_u32("s_ifreg", S_IFREG);
    print_u32("s_ifdir", S_IFDIR);
    print_u32("s_iflnk", S_IFLNK);

    print_section("Address space");
    print_int("prot_none", PROT_NONE);
    print_int("prot_read", PROT_READ);
    print_int("prot_write", PROT_WRITE);
    print_int("map_private", MAP_PRIVATE);
    print_int("map_fixed", MAP_FIXED);
    print_int("map_anonymous", MAP_ANONYMOUS);
    print_int("map_noreserve", MAP_NORESERVE);
    print_int("madv_dontneed", MADV_DONTNEED);
    print_uptr("map_failed", (unsigned long long)(size_t)MAP_FAILED);
    print_int("sc_pagesize", _SC_PAGESIZE);

    print_section("Advisory locks");
    print_int("lock_sh", LOCK_SH);
    print_int("lock_ex", LOCK_EX);
    print_int("lock_nb", LOCK_NB);
    print_int("lock_un", LOCK_UN);

    print_section("Signals and child processes");
    print_int("sigkill", SIGKILL);
    print_int("sigpipe", SIGPIPE);
    print_uptr("sig_ign", (unsigned long long)(size_t)SIG_IGN);
    print_int("posix_spawn_setsigdef", POSIX_SPAWN_SETSIGDEF);
    print_int("wait_signal_mask", observed_wait_signal_mask());
    print_int("wait_exit_shift", observed_wait_exit_shift());
    print_int("wait_exit_mask", observed_wait_exit_mask());

    print_section("Error numbers");
    print_int("eperm", EPERM);
    print_int("enoent", ENOENT);
    print_int("esrch", ESRCH);
    print_int("eintr", EINTR);
    print_int("eio", EIO);
    print_int("ebadf", EBADF);
    print_int("echild", ECHILD);
    print_int("eagain", EAGAIN);
    print_int("enomem", ENOMEM);
    print_int("eacces", EACCES);
    print_int("ebusy", EBUSY);
    print_int("eexist", EEXIST);
    print_int("exdev", EXDEV);
    print_int("enotdir", ENOTDIR);
    print_int("eisdir", EISDIR);
    print_int("einval", EINVAL);
    print_int("enfile", ENFILE);
    print_int("emfile", EMFILE);
    print_int("etxtbsy", ETXTBSY);
    print_int("efbig", EFBIG);
    print_int("enospc", ENOSPC);
    print_int("espipe", ESPIPE);
    print_int("erofs", EROFS);
    print_int("emlink", EMLINK);
    print_int("epipe", EPIPE);
    print_int("erange", ERANGE);
    print_int("ewouldblock", EWOULDBLOCK);
    print_int("enametoolong", ENAMETOOLONG);
    print_int("enosys", ENOSYS);
    print_int("enotempty", ENOTEMPTY);
    print_int("eloop", ELOOP);
    print_int("edquot", EDQUOT);
    print_int("eoverflow", EOVERFLOW);
    print_int("enotsup", ENOTSUP);
    print_int("eopnotsupp", EOPNOTSUPP);

    print_section("Thread, lock and spawn records");
    print_usize("size_pthread_t", sizeof(pthread_t));
    print_usize("align_pthread_t", _Alignof(pthread_t));
    print_usize("size_pthread_attr_t", sizeof(pthread_attr_t));
    print_usize("align_pthread_attr_t", _Alignof(pthread_attr_t));
    print_usize("size_pthread_mutex_t", sizeof(pthread_mutex_t));
    print_usize("align_pthread_mutex_t", _Alignof(pthread_mutex_t));
    print_usize("size_pthread_cond_t", sizeof(pthread_cond_t));
    print_usize("align_pthread_cond_t", _Alignof(pthread_cond_t));
    print_usize("size_posix_spawn_file_actions_t", sizeof(posix_spawn_file_actions_t));
    print_usize("align_posix_spawn_file_actions_t", _Alignof(posix_spawn_file_actions_t));
    print_usize("size_posix_spawnattr_t", sizeof(posix_spawnattr_t));
    print_usize("align_posix_spawnattr_t", _Alignof(posix_spawnattr_t));
    print_usize("size_sigset_t", sizeof(sigset_t));
    print_usize("align_sigset_t", _Alignof(sigset_t));
    print_usize("pthread_stack_min", (unsigned long long)PTHREAD_STACK_MIN);

    print_section("Time");
    print_usize("size_timespec", sizeof(struct timespec));
    print_usize("align_timespec", _Alignof(struct timespec));
    print_usize("offset_timespec_tv_sec", offsetof(struct timespec, tv_sec));
    print_usize("offset_timespec_tv_nsec", offsetof(struct timespec, tv_nsec));
    print_usize("size_timespec_tv_sec", FIELD_SIZE(struct timespec, tv_sec));
    print_usize("size_timespec_tv_nsec", FIELD_SIZE(struct timespec, tv_nsec));
}

#endif

#if defined(__linux__)

static void print_linux(void) {
    print_section("Linux system calls, made through libc's syscall");
    print_long("sys_statx", SYS_statx);
    print_long("sys_getdents64", SYS_getdents64);
    print_long("sys_sched_getaffinity", SYS_sched_getaffinity);

    print_section("Linux statx");
    print_int("at_fdcwd", AT_FDCWD);
    print_int("at_symlink_nofollow", AT_SYMLINK_NOFOLLOW);
    print_u32("statx_type", STATX_TYPE);
    print_u32("statx_mode", STATX_MODE);
    print_u32("statx_mtime", STATX_MTIME);
    print_u32("statx_ctime", STATX_CTIME);
    print_u32("statx_ino", STATX_INO);
    print_u32("statx_size", STATX_SIZE);
    print_usize("size_statx", sizeof(struct statx));
    print_usize("align_statx", _Alignof(struct statx));
    print_usize("offset_statx_stx_mask", offsetof(struct statx, stx_mask));
    print_usize("offset_statx_stx_mode", offsetof(struct statx, stx_mode));
    print_usize("offset_statx_stx_ino", offsetof(struct statx, stx_ino));
    print_usize("offset_statx_stx_size", offsetof(struct statx, stx_size));
    print_usize("offset_statx_stx_mtime", offsetof(struct statx, stx_mtime));
    print_usize("offset_statx_stx_ctime", offsetof(struct statx, stx_ctime));
    print_usize("offset_statx_stx_dev_major", offsetof(struct statx, stx_dev_major));
    print_usize("offset_statx_stx_dev_minor", offsetof(struct statx, stx_dev_minor));
    print_usize("size_statx_stx_mask", FIELD_SIZE(struct statx, stx_mask));
    print_usize("size_statx_stx_mode", FIELD_SIZE(struct statx, stx_mode));
    print_usize("size_statx_stx_ino", FIELD_SIZE(struct statx, stx_ino));
    print_usize("size_statx_stx_size", FIELD_SIZE(struct statx, stx_size));
    print_usize("size_statx_stx_dev_major", FIELD_SIZE(struct statx, stx_dev_major));
    print_usize("size_statx_stx_dev_minor", FIELD_SIZE(struct statx, stx_dev_minor));
    print_usize("size_statx_timestamp", sizeof(struct statx_timestamp));
    print_usize("offset_statx_timestamp_tv_sec", offsetof(struct statx_timestamp, tv_sec));
    print_usize("offset_statx_timestamp_tv_nsec", offsetof(struct statx_timestamp, tv_nsec));
    print_usize("size_statx_timestamp_tv_sec", FIELD_SIZE(struct statx_timestamp, tv_sec));
    print_usize("size_statx_timestamp_tv_nsec", FIELD_SIZE(struct statx_timestamp, tv_nsec));

    /* The kernel's struct linux_dirent64, which getdents64 fills, is not in
     * the user-space headers. On LP64 glibc struct dirent is that record
     * field for field (d_ino and d_off 64-bit, then d_reclen, d_type and
     * d_name), which the static assertions establish before it is printed. */
    _Static_assert(sizeof(((struct dirent*)0)->d_ino) == 8, "d_ino is 64-bit");
    _Static_assert(sizeof(((struct dirent*)0)->d_off) == 8, "d_off is 64-bit");
    _Static_assert(offsetof(struct dirent, d_reclen) == 16, "d_reclen follows d_ino and d_off");
    _Static_assert(offsetof(struct dirent, d_type) == 18, "d_type follows d_reclen");
    _Static_assert(offsetof(struct dirent, d_name) == 19, "d_name follows d_type");
    print_section("Linux directory entries (struct linux_dirent64)");
    print_usize("offset_linux_dirent64_d_reclen", offsetof(struct dirent, d_reclen));
    print_usize("offset_linux_dirent64_d_name", offsetof(struct dirent, d_name));
    print_usize("size_linux_dirent64_d_reclen", FIELD_SIZE(struct dirent, d_reclen));

    print_section("Linux clock");
    print_int("clock_monotonic", CLOCK_MONOTONIC);
}

#endif

#if defined(__APPLE__)

static void print_macos(void) {
    print_section("macOS files");
    print_int("f_setfd", F_SETFD);
    print_int("fd_cloexec", FD_CLOEXEC);
    print_int("f_fullfsync", F_FULLFSYNC);

    /* The 64-bit-inode struct stat and struct dirent, the default layouts of
     * the SDK on both architectures; os_macos.cpp binds the entry points that
     * fill them (lstat$INODE64, opendir$INODE64 and readdir$INODE64 on
     * x86-64, the plain names on AArch64). */
    print_section("macOS struct stat (64-bit inode)");
    print_usize("size_stat", sizeof(struct stat));
    print_usize("align_stat", _Alignof(struct stat));
    print_usize("offset_stat_st_dev", offsetof(struct stat, st_dev));
    print_usize("offset_stat_st_mode", offsetof(struct stat, st_mode));
    print_usize("offset_stat_st_ino", offsetof(struct stat, st_ino));
    print_usize("offset_stat_st_mtimespec", offsetof(struct stat, st_mtimespec));
    print_usize("offset_stat_st_ctimespec", offsetof(struct stat, st_ctimespec));
    print_usize("offset_stat_st_size", offsetof(struct stat, st_size));
    print_usize("size_stat_st_dev", FIELD_SIZE(struct stat, st_dev));
    print_usize("size_stat_st_mode", FIELD_SIZE(struct stat, st_mode));
    print_usize("size_stat_st_ino", FIELD_SIZE(struct stat, st_ino));
    print_usize("size_stat_st_size", FIELD_SIZE(struct stat, st_size));

    print_section("macOS struct dirent (64-bit inode)");
    print_usize("size_dirent", sizeof(struct dirent));
    print_usize("align_dirent", _Alignof(struct dirent));
    print_usize("offset_dirent_d_namlen", offsetof(struct dirent, d_namlen));
    print_usize("offset_dirent_d_name", offsetof(struct dirent, d_name));
    print_usize("size_dirent_d_namlen", FIELD_SIZE(struct dirent, d_namlen));
    print_usize("size_dirent_d_name", FIELD_SIZE(struct dirent, d_name));

    print_section("macOS processes and clock");
    print_int("posix_spawn_cloexec_default", POSIX_SPAWN_CLOEXEC_DEFAULT);
    print_int("clock_uptime_raw", CLOCK_UPTIME_RAW);
}

#endif

#if defined(_WIN32)

static void print_windows(void) {
    print_section("Windows access and sharing");
    print_u32("generic_read", GENERIC_READ);
    print_u32("generic_write", GENERIC_WRITE);
    print_u32("file_append_data", FILE_APPEND_DATA);
    print_u32("file_read_attributes", FILE_READ_ATTRIBUTES);
    print_u32("file_share_read", FILE_SHARE_READ);
    print_u32("file_share_write", FILE_SHARE_WRITE);
    print_u32("file_share_delete", FILE_SHARE_DELETE);

    print_section("Windows creation dispositions and flags");
    print_u32("create_new", CREATE_NEW);
    print_u32("open_existing", OPEN_EXISTING);
    print_u32("open_always", OPEN_ALWAYS);
    print_u32("file_attribute_normal", FILE_ATTRIBUTE_NORMAL);
    print_u32("file_flag_backup_semantics", FILE_FLAG_BACKUP_SEMANTICS);
    print_u32("file_flag_open_reparse_point", FILE_FLAG_OPEN_REPARSE_POINT);

    print_section("Windows file attributes and information classes");
    print_u32("file_attribute_directory", FILE_ATTRIBUTE_DIRECTORY);
    print_u32("file_attribute_reparse_point", FILE_ATTRIBUTE_REPARSE_POINT);
    print_u32("invalid_file_attributes", INVALID_FILE_ATTRIBUTES);
    print_u32("io_reparse_tag_symlink", IO_REPARSE_TAG_SYMLINK);
    print_u32("io_reparse_tag_mount_point", IO_REPARSE_TAG_MOUNT_POINT);
    print_int("file_basic_info_class", FileBasicInfo);
    print_int("file_attribute_tag_info_class", FileAttributeTagInfo);

    print_section("Windows address space and mappings");
    print_u32("mem_commit", MEM_COMMIT);
    print_u32("mem_reserve", MEM_RESERVE);
    print_u32("mem_decommit", MEM_DECOMMIT);
    print_u32("mem_release", MEM_RELEASE);
    print_u32("page_noaccess", PAGE_NOACCESS);
    print_u32("page_readonly", PAGE_READONLY);
    print_u32("page_readwrite", PAGE_READWRITE);
    print_u32("file_map_read", FILE_MAP_READ);

    print_section("Windows locks, moves and handles");
    print_u32("lockfile_fail_immediately", LOCKFILE_FAIL_IMMEDIATELY);
    print_u32("lockfile_exclusive_lock", LOCKFILE_EXCLUSIVE_LOCK);
    print_u32("movefile_replace_existing", MOVEFILE_REPLACE_EXISTING);
    print_u32("movefile_write_through", MOVEFILE_WRITE_THROUGH);
    print_u32("handle_flag_inherit", HANDLE_FLAG_INHERIT);
    print_u32("duplicate_same_access", DUPLICATE_SAME_ACCESS);
    print_isize("invalid_handle_value", (long long)(LONG_PTR)INVALID_HANDLE_VALUE);

    print_section("Windows processes and waits");
    print_u32("startf_usestdhandles", STARTF_USESTDHANDLES);
    print_u32("create_unicode_environment", CREATE_UNICODE_ENVIRONMENT);
    print_u32("std_input_handle", STD_INPUT_HANDLE);
    print_u32("std_output_handle", STD_OUTPUT_HANDLE);
    print_u32("std_error_handle", STD_ERROR_HANDLE);
    print_u32("infinite", INFINITE);
    print_u32("wait_object_0", WAIT_OBJECT_0);

    print_section("Windows directory search");
    print_int("find_ex_info_basic", FindExInfoBasic);
    print_int("find_ex_search_name_match", FindExSearchNameMatch);
    print_u32("find_first_ex_large_fetch", FIND_FIRST_EX_LARGE_FETCH);

    print_section("Windows error codes");
    print_u32("error_invalid_function", ERROR_INVALID_FUNCTION);
    print_u32("error_file_not_found", ERROR_FILE_NOT_FOUND);
    print_u32("error_path_not_found", ERROR_PATH_NOT_FOUND);
    print_u32("error_too_many_open_files", ERROR_TOO_MANY_OPEN_FILES);
    print_u32("error_access_denied", ERROR_ACCESS_DENIED);
    print_u32("error_invalid_handle", ERROR_INVALID_HANDLE);
    print_u32("error_not_enough_memory", ERROR_NOT_ENOUGH_MEMORY);
    print_u32("error_outofmemory", ERROR_OUTOFMEMORY);
    print_u32("error_invalid_drive", ERROR_INVALID_DRIVE);
    print_u32("error_not_same_device", ERROR_NOT_SAME_DEVICE);
    print_u32("error_no_more_files", ERROR_NO_MORE_FILES);
    print_u32("error_write_protect", ERROR_WRITE_PROTECT);
    print_u32("error_sharing_violation", ERROR_SHARING_VIOLATION);
    print_u32("error_lock_violation", ERROR_LOCK_VIOLATION);
    print_u32("error_handle_eof", ERROR_HANDLE_EOF);
    print_u32("error_handle_disk_full", ERROR_HANDLE_DISK_FULL);
    print_u32("error_not_supported", ERROR_NOT_SUPPORTED);
    print_u32("error_bad_netpath", ERROR_BAD_NETPATH);
    print_u32("error_network_access_denied", ERROR_NETWORK_ACCESS_DENIED);
    print_u32("error_file_exists", ERROR_FILE_EXISTS);
    print_u32("error_invalid_parameter", ERROR_INVALID_PARAMETER);
    print_u32("error_drive_locked", ERROR_DRIVE_LOCKED);
    print_u32("error_broken_pipe", ERROR_BROKEN_PIPE);
    print_u32("error_disk_full", ERROR_DISK_FULL);
    print_u32("error_invalid_name", ERROR_INVALID_NAME);
    print_u32("error_dir_not_empty", ERROR_DIR_NOT_EMPTY);
    print_u32("error_not_locked", ERROR_NOT_LOCKED);
    print_u32("error_bad_pathname", ERROR_BAD_PATHNAME);
    print_u32("error_lock_failed", ERROR_LOCK_FAILED);
    print_u32("error_busy", ERROR_BUSY);
    print_u32("error_already_exists", ERROR_ALREADY_EXISTS);
    print_u32("error_envvar_not_found", ERROR_ENVVAR_NOT_FOUND);
    print_u32("error_filename_exced_range", ERROR_FILENAME_EXCED_RANGE);
    print_u32("error_no_data", ERROR_NO_DATA);
    print_u32("error_directory", ERROR_DIRECTORY);
    print_u32("error_delete_pending", ERROR_DELETE_PENDING);
    print_u32("error_operation_aborted", ERROR_OPERATION_ABORTED);
    print_u32("error_user_mapped_file", ERROR_USER_MAPPED_FILE);
    print_u32("error_disk_quota_exceeded", ERROR_DISK_QUOTA_EXCEEDED);
    print_u32("error_privilege_not_held", ERROR_PRIVILEGE_NOT_HELD);
    print_u32("error_no_system_resources", ERROR_NO_SYSTEM_RESOURCES);
    print_u32("error_working_set_quota", ERROR_WORKING_SET_QUOTA);
    print_u32("error_pagefile_quota", ERROR_PAGEFILE_QUOTA);
    print_u32("error_commitment_limit", ERROR_COMMITMENT_LIMIT);
    print_u32("error_cant_access_file", ERROR_CANT_ACCESS_FILE);

    print_section("Windows records");
    print_usize("size_overlapped", sizeof(OVERLAPPED));
    print_usize("align_overlapped", _Alignof(OVERLAPPED));
    print_usize("offset_overlapped_offset", offsetof(OVERLAPPED, Offset));
    print_usize("offset_overlapped_offset_high", offsetof(OVERLAPPED, OffsetHigh));
    print_usize("size_by_handle_file_information", sizeof(BY_HANDLE_FILE_INFORMATION));
    print_usize("align_by_handle_file_information", _Alignof(BY_HANDLE_FILE_INFORMATION));
    print_usize("offset_by_handle_file_information_dw_file_attributes", offsetof(BY_HANDLE_FILE_INFORMATION, dwFileAttributes));
    print_usize("offset_by_handle_file_information_dw_volume_serial_number", offsetof(BY_HANDLE_FILE_INFORMATION, dwVolumeSerialNumber));
    print_usize("offset_by_handle_file_information_n_file_size_high", offsetof(BY_HANDLE_FILE_INFORMATION, nFileSizeHigh));
    print_usize("offset_by_handle_file_information_n_file_size_low", offsetof(BY_HANDLE_FILE_INFORMATION, nFileSizeLow));
    print_usize("offset_by_handle_file_information_n_file_index_high", offsetof(BY_HANDLE_FILE_INFORMATION, nFileIndexHigh));
    print_usize("offset_by_handle_file_information_n_file_index_low", offsetof(BY_HANDLE_FILE_INFORMATION, nFileIndexLow));
    print_usize("size_file_basic_info", sizeof(FILE_BASIC_INFO));
    print_usize("align_file_basic_info", _Alignof(FILE_BASIC_INFO));
    print_usize("offset_file_basic_info_last_write_time", offsetof(FILE_BASIC_INFO, LastWriteTime));
    print_usize("offset_file_basic_info_change_time", offsetof(FILE_BASIC_INFO, ChangeTime));
    print_usize("size_file_attribute_tag_info", sizeof(FILE_ATTRIBUTE_TAG_INFO));
    print_usize("align_file_attribute_tag_info", _Alignof(FILE_ATTRIBUTE_TAG_INFO));
    print_usize("offset_file_attribute_tag_info_reparse_tag", offsetof(FILE_ATTRIBUTE_TAG_INFO, ReparseTag));
    print_usize("size_win32_find_dataw", sizeof(WIN32_FIND_DATAW));
    print_usize("align_win32_find_dataw", _Alignof(WIN32_FIND_DATAW));
    print_usize("offset_win32_find_dataw_c_file_name", offsetof(WIN32_FIND_DATAW, cFileName));
    print_usize("units_win32_find_dataw_c_file_name", FIELD_SIZE(WIN32_FIND_DATAW, cFileName) / sizeof(WCHAR));
    print_usize("size_startupinfow", sizeof(STARTUPINFOW));
    print_usize("align_startupinfow", _Alignof(STARTUPINFOW));
    print_usize("offset_startupinfow_cb", offsetof(STARTUPINFOW, cb));
    print_usize("offset_startupinfow_dw_flags", offsetof(STARTUPINFOW, dwFlags));
    print_usize("offset_startupinfow_h_std_input", offsetof(STARTUPINFOW, hStdInput));
    print_usize("offset_startupinfow_h_std_output", offsetof(STARTUPINFOW, hStdOutput));
    print_usize("offset_startupinfow_h_std_error", offsetof(STARTUPINFOW, hStdError));
    print_usize("size_process_information", sizeof(PROCESS_INFORMATION));
    print_usize("align_process_information", _Alignof(PROCESS_INFORMATION));
    print_usize("offset_process_information_h_process", offsetof(PROCESS_INFORMATION, hProcess));
    print_usize("offset_process_information_h_thread", offsetof(PROCESS_INFORMATION, hThread));
    print_usize("offset_process_information_dw_process_id", offsetof(PROCESS_INFORMATION, dwProcessId));
    print_usize("size_security_attributes", sizeof(SECURITY_ATTRIBUTES));
    print_usize("align_security_attributes", _Alignof(SECURITY_ATTRIBUTES));
    print_usize("offset_security_attributes_n_length", offsetof(SECURITY_ATTRIBUTES, nLength));
    print_usize("offset_security_attributes_b_inherit_handle", offsetof(SECURITY_ATTRIBUTES, bInheritHandle));
    print_usize("size_srwlock", sizeof(SRWLOCK));
    print_usize("align_srwlock", _Alignof(SRWLOCK));
    print_usize("size_condition_variable", sizeof(CONDITION_VARIABLE));
    print_usize("align_condition_variable", _Alignof(CONDITION_VARIABLE));
    print_usize("size_system_info", sizeof(SYSTEM_INFO));
    print_usize("align_system_info", _Alignof(SYSTEM_INFO));
    print_usize("offset_system_info_dw_page_size", offsetof(SYSTEM_INFO, dwPageSize));
    print_usize("offset_system_info_dw_allocation_granularity", offsetof(SYSTEM_INFO, dwAllocationGranularity));
    print_usize("size_large_integer", sizeof(LARGE_INTEGER));
    print_usize("align_large_integer", _Alignof(LARGE_INTEGER));
}

#endif

int main(int argument_count, char** arguments) {
    if (argument_count != 5) {
        fprintf(stderr, "usage: observe_os <system> <version> <compiler> <date>\n");
        return 2;
    }
    print_head(arguments);
#if defined(__linux__) || defined(__APPLE__)
    print_posix();
#endif
#if defined(__linux__)
    print_linux();
#elif defined(__APPLE__)
    print_macos();
#elif defined(_WIN32)
    print_windows();
#else
#error "observe_os describes Linux, macOS and Windows only"
#endif
    print_tail();
    return 0;
}
