#pragma once

// Private to os_macos_aarch64.cpp, after os_foreign_macos.hpp: the libSystem
// stat and directory functions on macOS AArch64, by their link names.
// AArch64 has only the 64-bit-inode layouts, under the plain names (the same
// label macros add no suffix there). Each label is checked against the link
// name the facts recorded.

namespace mir::core::os::foreign {

extern "C" {

// <sys/stat.h>
int lstat(const char* path, StatRecord* record) __asm__("_lstat");

// <dirent.h>
DirectoryStream* opendir(const char* path) __asm__("_opendir");
DirectoryRecord* readdir(DirectoryStream* stream) __asm__("_readdir");

} // extern "C"

static_assert(posix::same_text(os_facts::link_lstat, "_lstat"), "lstat's link name as observed");
static_assert(posix::same_text(os_facts::link_opendir, "_opendir"), "opendir's link name as observed");
static_assert(posix::same_text(os_facts::link_readdir, "_readdir"), "readdir's link name as observed");

} // namespace mir::core::os::foreign
