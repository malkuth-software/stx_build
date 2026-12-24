#pragma once

// Private to os_windows_x86_64.cpp and os_windows_aarch64.cpp, which include
// the target's facts header first: the kernel32 entry points MIR binds, declared here with the types of the
// Windows SDK declarations named beside them (no vendor header is
// included). Windows is LLP64: DWORD and ULONG are `unsigned long` (32-bit),
// BOOL is `int`, SIZE_T and ULONG_PTR are `unsigned long long`, HANDLE and
// LPVOID are `void*`, UINT is `unsigned int`. WCHAR strings (LPCWSTR,
// LPWSTR) are declared as `u16` pointers, which the calling convention
// passes exactly as `wchar_t` pointers. WINAPI is __stdcall, which x86-64
// and AArch64 ignore; it is spelled as the SDK spells it. The records are
// byte records of the observed size and alignment, read and written at the
// observed field offsets. The linker binds these names through
// os_link_windows_kernel32.def; memcpy, memmove, memset and memcmp come from
// ntdll through os_link_windows_ntdll.def.

#include "mir/core/os.hpp"

#define MIR_WINAPI __stdcall

namespace mir::core::os::foreign {

// ---- Records -------------------------------------------------------------

struct Overlapped {
    alignas(os_facts::align_overlapped) u8 bytes[os_facts::size_overlapped];
};

struct ByHandleFileInformation {
    alignas(os_facts::align_by_handle_file_information) u8 bytes[os_facts::size_by_handle_file_information];
};

struct FileBasicInfo {
    alignas(os_facts::align_file_basic_info) u8 bytes[os_facts::size_file_basic_info];
};

struct FileAttributeTagInfo {
    alignas(os_facts::align_file_attribute_tag_info) u8 bytes[os_facts::size_file_attribute_tag_info];
};

struct Win32FindDataW {
    alignas(os_facts::align_win32_find_dataw) u8 bytes[os_facts::size_win32_find_dataw];
};

struct StartupInfoW {
    alignas(os_facts::align_startupinfow) u8 bytes[os_facts::size_startupinfow];
};

struct ProcessInformation {
    alignas(os_facts::align_process_information) u8 bytes[os_facts::size_process_information];
};

struct SecurityAttributes {
    alignas(os_facts::align_security_attributes) u8 bytes[os_facts::size_security_attributes];
};

struct SrwLock {
    alignas(os_facts::align_srwlock) u8 bytes[os_facts::size_srwlock];
};

struct ConditionVariable {
    alignas(os_facts::align_condition_variable) u8 bytes[os_facts::size_condition_variable];
};

struct SystemInfo {
    alignas(os_facts::align_system_info) u8 bytes[os_facts::size_system_info];
};

// LARGE_INTEGER: a union whose QuadPart (LONGLONG) is the only member MIR
// reads.
struct LargeInteger {
    alignas(os_facts::align_large_integer) u8 bytes[os_facts::size_large_integer];
};

// FILE_END_OF_FILE_INFO: one LARGE_INTEGER, EndOfFile.
struct FileEndOfFileInfo {
    alignas(os_facts::align_file_end_of_file_info) u8 bytes[os_facts::size_file_end_of_file_info];
};

// LPTHREAD_START_ROUTINE: DWORD (WINAPI*)(LPVOID).
using ThreadStartRoutine = unsigned long(MIR_WINAPI*)(void* parameter);

extern "C" {

// <memoryapi.h>
void* MIR_WINAPI VirtualAlloc(void* address, unsigned long long size, unsigned long allocation_type, unsigned long protect);
int MIR_WINAPI VirtualFree(void* address, unsigned long long size, unsigned long free_type);
void* MIR_WINAPI CreateFileMappingW(void* file, SecurityAttributes* attributes, unsigned long protect, unsigned long maximum_size_high, unsigned long maximum_size_low, const u16* name);
void* MIR_WINAPI MapViewOfFile(void* mapping, unsigned long desired_access, unsigned long offset_high, unsigned long offset_low, unsigned long long bytes_to_map);
int MIR_WINAPI UnmapViewOfFile(const void* base_address);
int MIR_WINAPI FlushViewOfFile(const void* base_address, unsigned long long bytes_to_flush);

// <sysinfoapi.h>
void MIR_WINAPI GetSystemInfo(SystemInfo* info);

// <fileapi.h>
void* MIR_WINAPI CreateFileW(const u16* name, unsigned long desired_access, unsigned long share_mode, SecurityAttributes* attributes, unsigned long creation_disposition, unsigned long flags_and_attributes, void* template_file);
int MIR_WINAPI ReadFile(void* file, void* buffer, unsigned long bytes_to_read, unsigned long* bytes_read, Overlapped* overlapped);
int MIR_WINAPI WriteFile(void* file, const void* buffer, unsigned long bytes_to_write, unsigned long* bytes_written, Overlapped* overlapped);
int MIR_WINAPI GetFileSizeEx(void* file, LargeInteger* size);
int MIR_WINAPI FlushFileBuffers(void* file);
int MIR_WINAPI DeleteFileW(const u16* name);
int MIR_WINAPI RemoveDirectoryW(const u16* name);
int MIR_WINAPI CreateDirectoryW(const u16* name, SecurityAttributes* attributes);
unsigned long MIR_WINAPI GetFileAttributesW(const u16* name);
int MIR_WINAPI GetFileInformationByHandle(void* file, ByHandleFileInformation* information);
// FINDEX_INFO_LEVELS and FINDEX_SEARCH_OPS are enumerations: int.
void* MIR_WINAPI FindFirstFileExW(const u16* name, int info_level, void* find_data, int search_op, void* search_filter, unsigned long additional_flags);
int MIR_WINAPI FindNextFileW(void* find, Win32FindDataW* find_data);
int MIR_WINAPI FindClose(void* find);
int MIR_WINAPI LockFileEx(void* file, unsigned long flags, unsigned long reserved, unsigned long bytes_low, unsigned long bytes_high, Overlapped* overlapped);
int MIR_WINAPI UnlockFileEx(void* file, unsigned long reserved, unsigned long bytes_low, unsigned long bytes_high, Overlapped* overlapped);
unsigned long MIR_WINAPI GetCurrentDirectoryW(unsigned long buffer_length, u16* buffer);

// <winbase.h>
int MIR_WINAPI MoveFileExW(const u16* existing, const u16* replacement, unsigned long flags);
// FILE_INFO_BY_HANDLE_CLASS is an enumeration: int.
int MIR_WINAPI GetFileInformationByHandleEx(void* file, int information_class, void* information, unsigned long buffer_size);
int MIR_WINAPI GetProcessAffinityMask(void* process, unsigned long long* process_mask, unsigned long long* system_mask);
int MIR_WINAPI SetFileInformationByHandle(void* file, int information_class, void* information, unsigned long buffer_size);
// <libloaderapi.h>: HMODULE is a HANDLE; null names the executable.
unsigned long MIR_WINAPI GetModuleFileNameW(void* module, u16* file_name, unsigned long size);

// <handleapi.h>
int MIR_WINAPI CloseHandle(void* handle);
int MIR_WINAPI SetHandleInformation(void* handle, unsigned long mask, unsigned long flags);
int MIR_WINAPI DuplicateHandle(void* source_process, void* source, void* target_process, void** target, unsigned long desired_access, int inherit, unsigned long options);

// <processthreadsapi.h>
void* MIR_WINAPI CreateThread(SecurityAttributes* attributes, unsigned long long stack_size, ThreadStartRoutine start, void* parameter, unsigned long creation_flags, unsigned long* thread_id);
void* MIR_WINAPI GetCurrentProcess();
unsigned long MIR_WINAPI GetCurrentProcessId();
int MIR_WINAPI CreateProcessW(const u16* application_name, u16* command_line, SecurityAttributes* process_attributes, SecurityAttributes* thread_attributes, int inherit_handles, unsigned long creation_flags, void* environment, const u16* current_directory, StartupInfoW* startup_info, ProcessInformation* process_information);
int MIR_WINAPI GetExitCodeProcess(void* process, unsigned long* exit_code);
int MIR_WINAPI TerminateProcess(void* process, unsigned int exit_code);
[[noreturn]] void MIR_WINAPI ExitProcess(unsigned int exit_code);

// <synchapi.h>
unsigned long MIR_WINAPI WaitForSingleObject(void* handle, unsigned long milliseconds);
void MIR_WINAPI InitializeSRWLock(SrwLock* lock);
void MIR_WINAPI AcquireSRWLockExclusive(SrwLock* lock);
void MIR_WINAPI ReleaseSRWLockExclusive(SrwLock* lock);
void MIR_WINAPI InitializeConditionVariable(ConditionVariable* condition);
int MIR_WINAPI SleepConditionVariableSRW(ConditionVariable* condition, SrwLock* lock, unsigned long milliseconds, unsigned long flags);
void MIR_WINAPI WakeConditionVariable(ConditionVariable* condition);

// <profileapi.h>
int MIR_WINAPI QueryPerformanceCounter(LargeInteger* count);
int MIR_WINAPI QueryPerformanceFrequency(LargeInteger* frequency);

// <namedpipeapi.h>
int MIR_WINAPI CreatePipe(void** read_pipe, void** write_pipe, SecurityAttributes* attributes, unsigned long size);

// <processenv.h>
unsigned long MIR_WINAPI GetEnvironmentVariableW(const u16* name, u16* buffer, unsigned long size);
void* MIR_WINAPI GetStdHandle(unsigned long std_handle);
u16* MIR_WINAPI GetCommandLineW();

// <errhandlingapi.h>
unsigned long MIR_WINAPI GetLastError();
void MIR_WINAPI SetLastError(unsigned long error);

} // extern "C"

} // namespace mir::core::os::foreign
