#pragma once

// Private to os_macos_x86_64.cpp, after os_foreign_macos.hpp: the libSystem
// stat and directory functions on macOS x86-64, by their link names. The
// plain x86-64 names keep the 32-bit-inode layouts of Mac OS X 10.4; the
// 64-bit-inode functions the facts describe are the $INODE64 symbols, as
// sys/stat.h and dirent.h label them (__DARWIN_INODE64, __DARWIN_ALIAS_I).
// Each label is checked against the link name the facts recorded.

namespace mir::core::os::foreign {

extern "C" {

// <sys/stat.h>
int lstat(const char* path, StatRecord* record) __asm__("_lstat$INODE64");

// <dirent.h>
DirectoryStream* opendir(const char* path) __asm__("_opendir$INODE64");
DirectoryRecord* readdir(DirectoryStream* stream) __asm__("_readdir$INODE64");

} // extern "C"

static_assert(posix::same_text(os_facts::link_lstat, "_lstat$INODE64"), "lstat's link name as observed");
static_assert(posix::same_text(os_facts::link_opendir, "_opendir$INODE64"), "opendir's link name as observed");
static_assert(posix::same_text(os_facts::link_readdir, "_readdir$INODE64"), "readdir's link name as observed");

} // namespace mir::core::os::foreign
