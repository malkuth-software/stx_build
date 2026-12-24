#pragma once

// The facts of one operating-system interface, printed by
// mir/core/tools/observe_os.c. Regenerate on the system described; do
// not edit.
//
// System: Windows, AArch64 (aarch64-pc-windows-msvc)
// Version: written by hand from the Windows SDK 10.0.22621 headers (winnt.h, winbase.h, fileapi.h, minwinbase.h, minwindef.h, processthreadsapi.h, synchapi.h, sysinfoapi.h, handleapi.h, memoryapi.h, winerror.h) and the Win32 API documentation; replace with observed output
// Compiler: none (written by hand)
// Date: 2026-12-23

#include "mir/core/base.hpp"

namespace mir::core::os_facts {

// Windows access and sharing

inline constexpr u32 generic_read = 0x80000000;
inline constexpr u32 generic_write = 0x40000000;
inline constexpr u32 file_append_data = 0x4;
inline constexpr u32 file_read_attributes = 0x80;
inline constexpr u32 file_share_read = 0x1;
inline constexpr u32 file_share_write = 0x2;
inline constexpr u32 file_share_delete = 0x4;

// Windows creation dispositions and flags

inline constexpr u32 create_new = 0x1;
inline constexpr u32 open_existing = 0x3;
inline constexpr u32 open_always = 0x4;
inline constexpr u32 file_attribute_normal = 0x80;
inline constexpr u32 file_flag_backup_semantics = 0x2000000;
inline constexpr u32 file_flag_open_reparse_point = 0x200000;

// Windows file attributes and information classes

inline constexpr u32 file_attribute_directory = 0x10;
inline constexpr u32 file_attribute_reparse_point = 0x400;
inline constexpr u32 invalid_file_attributes = 0xffffffff;
inline constexpr u32 io_reparse_tag_symlink = 0xa000000c;
inline constexpr u32 io_reparse_tag_mount_point = 0xa0000003;
inline constexpr int file_basic_info_class = 0;
inline constexpr int file_attribute_tag_info_class = 9;

// Windows address space and mappings

inline constexpr u32 mem_commit = 0x1000;
inline constexpr u32 mem_reserve = 0x2000;
inline constexpr u32 mem_decommit = 0x4000;
inline constexpr u32 mem_release = 0x8000;
inline constexpr u32 page_noaccess = 0x1;
inline constexpr u32 page_readonly = 0x2;
inline constexpr u32 page_readwrite = 0x4;
inline constexpr u32 file_map_read = 0x4;

// Windows locks, moves and handles

inline constexpr u32 lockfile_fail_immediately = 0x1;
inline constexpr u32 lockfile_exclusive_lock = 0x2;
inline constexpr u32 movefile_replace_existing = 0x1;
inline constexpr u32 movefile_write_through = 0x8;
inline constexpr u32 handle_flag_inherit = 0x1;
inline constexpr u32 duplicate_same_access = 0x2;
inline constexpr isize invalid_handle_value = -1;

// Windows processes and waits

inline constexpr u32 startf_usestdhandles = 0x100;
inline constexpr u32 create_unicode_environment = 0x400;
inline constexpr u32 std_input_handle = 0xfffffff6;
inline constexpr u32 std_output_handle = 0xfffffff5;
inline constexpr u32 std_error_handle = 0xfffffff4;
inline constexpr u32 infinite = 0xffffffff;
inline constexpr u32 wait_object_0 = 0x0;

// Windows directory search

inline constexpr int find_ex_info_basic = 1;
inline constexpr int find_ex_search_name_match = 0;
inline constexpr u32 find_first_ex_large_fetch = 0x2;

// Windows error codes

inline constexpr u32 error_invalid_function = 0x1;
inline constexpr u32 error_file_not_found = 0x2;
inline constexpr u32 error_path_not_found = 0x3;
inline constexpr u32 error_too_many_open_files = 0x4;
inline constexpr u32 error_access_denied = 0x5;
inline constexpr u32 error_invalid_handle = 0x6;
inline constexpr u32 error_not_enough_memory = 0x8;
inline constexpr u32 error_outofmemory = 0xe;
inline constexpr u32 error_invalid_drive = 0xf;
inline constexpr u32 error_not_same_device = 0x11;
inline constexpr u32 error_no_more_files = 0x12;
inline constexpr u32 error_write_protect = 0x13;
inline constexpr u32 error_sharing_violation = 0x20;
inline constexpr u32 error_lock_violation = 0x21;
inline constexpr u32 error_handle_eof = 0x26;
inline constexpr u32 error_handle_disk_full = 0x27;
inline constexpr u32 error_not_supported = 0x32;
inline constexpr u32 error_bad_netpath = 0x35;
inline constexpr u32 error_network_access_denied = 0x41;
inline constexpr u32 error_file_exists = 0x50;
inline constexpr u32 error_invalid_parameter = 0x57;
inline constexpr u32 error_drive_locked = 0x6c;
inline constexpr u32 error_broken_pipe = 0x6d;
inline constexpr u32 error_disk_full = 0x70;
inline constexpr u32 error_invalid_name = 0x7b;
inline constexpr u32 error_dir_not_empty = 0x91;
inline constexpr u32 error_not_locked = 0x9e;
inline constexpr u32 error_bad_pathname = 0xa1;
inline constexpr u32 error_lock_failed = 0xa7;
inline constexpr u32 error_busy = 0xaa;
inline constexpr u32 error_already_exists = 0xb7;
inline constexpr u32 error_envvar_not_found = 0xcb;
inline constexpr u32 error_filename_exced_range = 0xce;
inline constexpr u32 error_no_data = 0xe8;
inline constexpr u32 error_directory = 0x10b;
inline constexpr u32 error_delete_pending = 0x12f;
inline constexpr u32 error_operation_aborted = 0x3e3;
inline constexpr u32 error_user_mapped_file = 0x4c8;
inline constexpr u32 error_disk_quota_exceeded = 0x50f;
inline constexpr u32 error_privilege_not_held = 0x522;
inline constexpr u32 error_no_system_resources = 0x5aa;
inline constexpr u32 error_working_set_quota = 0x5ad;
inline constexpr u32 error_pagefile_quota = 0x5ae;
inline constexpr u32 error_commitment_limit = 0x5af;
inline constexpr u32 error_cant_access_file = 0x780;

// Windows records

inline constexpr usize size_overlapped = 32;
inline constexpr usize align_overlapped = 8;
inline constexpr usize offset_overlapped_offset = 16;
inline constexpr usize offset_overlapped_offset_high = 20;
inline constexpr usize size_by_handle_file_information = 52;
inline constexpr usize align_by_handle_file_information = 4;
inline constexpr usize offset_by_handle_file_information_dw_file_attributes = 0;
inline constexpr usize offset_by_handle_file_information_dw_volume_serial_number = 28;
inline constexpr usize offset_by_handle_file_information_n_file_size_high = 32;
inline constexpr usize offset_by_handle_file_information_n_file_size_low = 36;
inline constexpr usize offset_by_handle_file_information_n_file_index_high = 44;
inline constexpr usize offset_by_handle_file_information_n_file_index_low = 48;
inline constexpr usize size_file_basic_info = 40;
inline constexpr usize align_file_basic_info = 8;
inline constexpr usize offset_file_basic_info_last_write_time = 16;
inline constexpr usize offset_file_basic_info_change_time = 24;
inline constexpr usize size_file_attribute_tag_info = 8;
inline constexpr usize align_file_attribute_tag_info = 4;
inline constexpr usize offset_file_attribute_tag_info_reparse_tag = 4;
inline constexpr usize size_win32_find_dataw = 592;
inline constexpr usize align_win32_find_dataw = 4;
inline constexpr usize offset_win32_find_dataw_c_file_name = 44;
inline constexpr usize units_win32_find_dataw_c_file_name = 260;
inline constexpr usize size_startupinfow = 104;
inline constexpr usize align_startupinfow = 8;
inline constexpr usize offset_startupinfow_cb = 0;
inline constexpr usize offset_startupinfow_dw_flags = 60;
inline constexpr usize offset_startupinfow_h_std_input = 80;
inline constexpr usize offset_startupinfow_h_std_output = 88;
inline constexpr usize offset_startupinfow_h_std_error = 96;
inline constexpr usize size_process_information = 24;
inline constexpr usize align_process_information = 8;
inline constexpr usize offset_process_information_h_process = 0;
inline constexpr usize offset_process_information_h_thread = 8;
inline constexpr usize offset_process_information_dw_process_id = 16;
inline constexpr usize size_security_attributes = 24;
inline constexpr usize align_security_attributes = 8;
inline constexpr usize offset_security_attributes_n_length = 0;
inline constexpr usize offset_security_attributes_b_inherit_handle = 16;
inline constexpr usize size_srwlock = 8;
inline constexpr usize align_srwlock = 8;
inline constexpr usize size_condition_variable = 8;
inline constexpr usize align_condition_variable = 8;
inline constexpr usize size_system_info = 48;
inline constexpr usize align_system_info = 8;
inline constexpr usize offset_system_info_dw_page_size = 4;
inline constexpr usize offset_system_info_dw_allocation_granularity = 40;
inline constexpr usize size_large_integer = 8;
inline constexpr usize align_large_integer = 8;

} // namespace mir::core::os_facts
