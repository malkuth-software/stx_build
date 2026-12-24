// MIR.Core module 2, `os`, for Windows on x86-64 and AArch64, binding
// kernel32 by name and no C runtime. The process entry is mir_entry, linked
// with /entry:mir_entry; __chkstk comes from os_windows_chkstk_<arch>.S and
// memcpy, memmove, memset and memcmp from ntdll.
//
// Paths cross the boundary as UTF-8 and are converted here, by this file's
// own converter, to UTF-16 in a local buffer: '/' becomes '\', an absolute
// path gains the verbatim prefix (\\?\ for a drive, \\?\UNC\ for a share) so
// that MAX_PATH does not apply, and ill-formed UTF-8 or an encoded surrogate
// is refused with `invalid`. Verbatim paths are not normalized by Win32, so
// "." and ".." components in an absolute path reach the file system as
// names. Names coming back (listings, the current directory, environment
// values, arguments) are converted from UTF-16 to UTF-8; an unpaired
// surrogate, which UTF-8 cannot carry, is `unsupported`.

#include "os_foreign_windows.hpp"

namespace mir::core::os {

static_assert(sizeof(u16) == 2, "UTF-16 code units");
static_assert(sizeof(Parker) == 192 && alignof(Parker) == 16, "Parker is 192 bytes, 16-aligned (os.hpp)");
static_assert(os_facts::invalid_handle_value == file_closed, "INVALID_HANDLE_VALUE is the closed File");
static_assert(os_facts::size_large_integer == sizeof(i64), "LARGE_INTEGER is 64-bit");
static_assert(os_facts::offset_overlapped_offset_high + sizeof(u32) <= os_facts::size_overlapped, "OVERLAPPED offsets");
static_assert(os_facts::offset_by_handle_file_information_n_file_index_low + sizeof(u32) <= os_facts::size_by_handle_file_information, "BY_HANDLE_FILE_INFORMATION offsets");
static_assert(os_facts::offset_file_basic_info_change_time + sizeof(i64) <= os_facts::size_file_basic_info, "FILE_BASIC_INFO offsets");
static_assert(os_facts::offset_file_attribute_tag_info_reparse_tag + sizeof(u32) <= os_facts::size_file_attribute_tag_info, "FILE_ATTRIBUTE_TAG_INFO offsets");
static_assert(os_facts::offset_win32_find_dataw_c_file_name + 2 * os_facts::units_win32_find_dataw_c_file_name <= os_facts::size_win32_find_dataw, "WIN32_FIND_DATAW cFileName");
static_assert(os_facts::offset_startupinfow_h_std_error + sizeof(void*) <= os_facts::size_startupinfow, "STARTUPINFOW offsets");
static_assert(os_facts::offset_process_information_dw_process_id + sizeof(u32) <= os_facts::size_process_information, "PROCESS_INFORMATION offsets");
static_assert(os_facts::offset_security_attributes_b_inherit_handle + sizeof(int) <= os_facts::size_security_attributes, "SECURITY_ATTRIBUTES offsets");
static_assert(os_facts::offset_system_info_dw_allocation_granularity + sizeof(u32) <= os_facts::size_system_info, "SYSTEM_INFO offsets");
static_assert(os_facts::align_srwlock <= 16 && os_facts::align_condition_variable <= 16, "Parker storage is 16-aligned");

namespace {

// The largest transfer asked of ReadFile or WriteFile in one call.
constexpr unsigned long io_chunk_bytes = 1UL << 30;

// The largest file offset LONGLONG represents.
constexpr u64 max_file_offset = 0x7fffffffffffffffULL;

constexpr usize minimum_stack_bytes = usize{64} << 10;

// A converted path: at most path_limit - 1 UTF-16 units from as many UTF-8
// bytes, plus "\\?\UNC" in place of one leading slash (6 more), plus the
// "\*" a listing appends (2), plus the terminator.
constexpr usize wide_path_units = path_limit + 8;

// CreateProcessW's command-line limit, terminator included.
constexpr usize command_line_units = 32767;

// The byte LockFileEx locks: offset 2^64 - 2, which no read or write reaches.
constexpr unsigned long lock_offset_low = 0xfffffffeUL;
constexpr unsigned long lock_offset_high = 0xffffffffUL;

// 100-nanosecond intervals from 1601-01-01 to 1970-01-01.
constexpr i64 windows_epoch_intervals = 116444736000000000LL;

constexpr u64 nanoseconds_per_second = 1000000000ULL;

// The exit code TerminateProcess gives a killed child: 128 + SIGKILL, as a
// POSIX shell would report it.
constexpr unsigned int killed_exit_code = 137;

// ---- Records -------------------------------------------------------------

template <typename T>
[[nodiscard]] T load_field(const u8* record, usize offset) {
    T value = {};
    __builtin_memcpy(&value, record + offset, sizeof(T));
    return value;
}

template <typename T>
void store_field(u8* record, usize offset, T value) {
    __builtin_memcpy(record + offset, &value, sizeof(T));
}

[[nodiscard]] void* handle_of(File file) {
    return reinterpret_cast<void*>(file.handle);
}

[[nodiscard]] File file_of(void* handle) {
    File file = {reinterpret_cast<isize>(handle)};
    return file;
}

[[nodiscard]] bool is_invalid_handle(void* handle) {
    return reinterpret_cast<isize>(handle) == os_facts::invalid_handle_value;
}

[[nodiscard]] foreign::Overlapped overlapped_at(unsigned long low, unsigned long high) {
    foreign::Overlapped overlapped = {};
    store_field<u32>(overlapped.bytes, os_facts::offset_overlapped_offset, static_cast<u32>(low));
    store_field<u32>(overlapped.bytes, os_facts::offset_overlapped_offset_high, static_cast<u32>(high));
    return overlapped;
}

[[nodiscard]] foreign::Overlapped overlapped_at_offset(u64 offset) {
    return overlapped_at(static_cast<unsigned long>(offset & 0xffffffffULL), static_cast<unsigned long>(offset >> 32));
}

[[nodiscard]] foreign::SecurityAttributes inheritable_attributes() {
    foreign::SecurityAttributes attributes = {};
    store_field<u32>(attributes.bytes, os_facts::offset_security_attributes_n_length, static_cast<u32>(os_facts::size_security_attributes));
    store_field<int>(attributes.bytes, os_facts::offset_security_attributes_b_inherit_handle, 1);
    return attributes;
}

// ---- Status translation --------------------------------------------------

struct ErrorStatus {
    unsigned long error;
    Status status;
};

// The one table of Windows.
constexpr ErrorStatus error_statuses[] = {
    {os_facts::error_file_not_found, Status::missing},
    {os_facts::error_path_not_found, Status::missing},
    {os_facts::error_invalid_drive, Status::missing},
    {os_facts::error_bad_netpath, Status::missing},
    {os_facts::error_delete_pending, Status::missing},
    {os_facts::error_file_exists, Status::exists},
    {os_facts::error_already_exists, Status::exists},
    {os_facts::error_access_denied, Status::denied},
    {os_facts::error_write_protect, Status::denied},
    {os_facts::error_network_access_denied, Status::denied},
    {os_facts::error_privilege_not_held, Status::denied},
    {os_facts::error_cant_access_file, Status::denied},
    {os_facts::error_sharing_violation, Status::busy},
    {os_facts::error_lock_violation, Status::busy},
    {os_facts::error_lock_failed, Status::busy},
    {os_facts::error_busy, Status::busy},
    {os_facts::error_drive_locked, Status::busy},
    {os_facts::error_user_mapped_file, Status::busy},
    {os_facts::error_too_many_open_files, Status::limit},
    {os_facts::error_not_enough_memory, Status::limit},
    {os_facts::error_outofmemory, Status::limit},
    {os_facts::error_handle_disk_full, Status::limit},
    {os_facts::error_disk_full, Status::limit},
    {os_facts::error_filename_exced_range, Status::limit},
    {os_facts::error_disk_quota_exceeded, Status::limit},
    {os_facts::error_no_system_resources, Status::limit},
    {os_facts::error_working_set_quota, Status::limit},
    {os_facts::error_pagefile_quota, Status::limit},
    {os_facts::error_commitment_limit, Status::limit},
    {os_facts::error_invalid_handle, Status::invalid},
    {os_facts::error_invalid_parameter, Status::invalid},
    {os_facts::error_invalid_name, Status::invalid},
    {os_facts::error_bad_pathname, Status::invalid},
    {os_facts::error_directory, Status::invalid},
    {os_facts::error_dir_not_empty, Status::invalid},
    {os_facts::error_not_locked, Status::invalid},
    {os_facts::error_not_supported, Status::unsupported},
    {os_facts::error_not_same_device, Status::unsupported},
    {os_facts::error_invalid_function, Status::unsupported},
};

[[nodiscard]] Status status_from_error(unsigned long error) {
    for (const ErrorStatus& entry : error_statuses) {
        if (entry.error == error) {
            return entry.status;
        }
    }
    return Status::io;
}

[[nodiscard]] Status last_status() {
    return status_from_error(foreign::GetLastError());
}

// ---- UTF-8 and UTF-16 ----------------------------------------------------

// Decodes the scalar value at text[index] and advances `index` past it;
// false for an ill-formed sequence (a stray continuation byte, an overlong
// form, an encoded surrogate, a value beyond U+10FFFF, a truncated tail).
[[nodiscard]] bool decode_utf8(Bytes text, usize& index, u32& scalar) {
    u8 lead = text[index];
    if (lead < 0x80) {
        scalar = lead;
        index = index + 1;
        return true;
    }
    usize length = 0;
    u32 value = 0;
    u32 smallest = 0;
    if ((lead & 0xe0) == 0xc0) {
        length = 2;
        value = lead & 0x1f;
        smallest = 0x80;
    } else if ((lead & 0xf0) == 0xe0) {
        length = 3;
        value = lead & 0x0f;
        smallest = 0x800;
    } else if ((lead & 0xf8) == 0xf0) {
        length = 4;
        value = lead & 0x07;
        smallest = 0x10000;
    } else {
        return false;
    }
    if (text.count - index < length) {
        return false;
    }
    for (usize k = 1; k < length; ++k) {
        u8 next = text[index + k];
        if ((next & 0xc0) != 0x80) {
            return false;
        }
        value = (value << 6) | (next & 0x3f);
    }
    bool is_surrogate = value >= 0xd800 && value <= 0xdfff;
    if (value < smallest || value > 0x10ffff || is_surrogate) {
        return false;
    }
    scalar = value;
    index = index + length;
    return true;
}

// Decodes the scalar value at units[index] and advances `index`; false for
// an unpaired surrogate.
[[nodiscard]] bool decode_utf16(const u16* units, usize count, usize& index, u32& scalar) {
    u32 first = units[index];
    if (first < 0xd800 || first > 0xdfff) {
        scalar = first;
        index = index + 1;
        return true;
    }
    if (first > 0xdbff || count - index < 2) {
        return false;
    }
    u32 second = units[index + 1];
    if (second < 0xdc00 || second > 0xdfff) {
        return false;
    }
    scalar = 0x10000 + (((first - 0xd800) << 10) | (second - 0xdc00));
    index = index + 2;
    return true;
}

[[nodiscard]] usize utf8_bytes_of(u32 scalar) {
    if (scalar < 0x80) {
        return 1;
    }
    if (scalar < 0x800) {
        return 2;
    }
    if (scalar < 0x10000) {
        return 3;
    }
    return 4;
}

// Writes the UTF-8 form of `scalar` at `out`, which has room for it.
usize put_utf8(u8* out, u32 scalar) {
    usize length = utf8_bytes_of(scalar);
    if (length == 1) {
        out[0] = static_cast<u8>(scalar);
    } else if (length == 2) {
        out[0] = static_cast<u8>(0xc0 | (scalar >> 6));
        out[1] = static_cast<u8>(0x80 | (scalar & 0x3f));
    } else if (length == 3) {
        out[0] = static_cast<u8>(0xe0 | (scalar >> 12));
        out[1] = static_cast<u8>(0x80 | ((scalar >> 6) & 0x3f));
        out[2] = static_cast<u8>(0x80 | (scalar & 0x3f));
    } else {
        out[0] = static_cast<u8>(0xf0 | (scalar >> 18));
        out[1] = static_cast<u8>(0x80 | ((scalar >> 12) & 0x3f));
        out[2] = static_cast<u8>(0x80 | ((scalar >> 6) & 0x3f));
        out[3] = static_cast<u8>(0x80 | (scalar & 0x3f));
    }
    return length;
}

// The UTF-8 length of units[0, count); `unsupported` for an unpaired
// surrogate.
[[nodiscard]] Result<usize> utf8_length(const u16* units, usize count) {
    usize length = 0;
    usize index = 0;
    while (index < count) {
        u32 scalar = 0;
        if (!decode_utf16(units, count, index, scalar)) {
            return failure<usize>(Status::unsupported);
        }
        length = length + utf8_bytes_of(scalar);
    }
    return success(length);
}

// Writes the UTF-8 form of units[0, count), already measured by
// utf8_length, at `out`.
void utf8_write(const u16* units, usize count, u8* out) {
    usize index = 0;
    usize written = 0;
    while (index < count) {
        u32 scalar = 0;
        bool decoded = decode_utf16(units, count, index, scalar);
        require(decoded, MIR_SITE);
        written = written + put_utf8(out + written, scalar);
    }
}

// UTF-8 of units[0, count) into `storage`: its length, `limit` with the
// length required when the storage is shorter, `unsupported` for an
// unpaired surrogate. Storage contents are unspecified on failure.
[[nodiscard]] Result<usize> narrow_into(const u16* units, usize count, MutableBytes storage) {
    Result<usize> length = utf8_length(units, count);
    if (length.status != Status::ok) {
        return length;
    }
    if (length.value > storage.count) {
        return failure<usize>(Status::limit, length.value);
    }
    utf8_write(units, count, storage.data);
    return success(length.value);
}

// A sink of UTF-16 units: with `units` null it only counts, so one routine
// both measures and writes a command line or an environment block.
struct WideWriter {
    u16* units;
    usize count;
    usize capacity;
};

void writer_put(WideWriter& writer, u16 unit) {
    if (writer.units != nullptr) {
        require(writer.count < writer.capacity, MIR_SITE);
        writer.units[writer.count] = unit;
    }
    writer.count = writer.count + 1;
}

void writer_put_scalar(WideWriter& writer, u32 scalar) {
    if (scalar < 0x10000) {
        writer_put(writer, static_cast<u16>(scalar));
        return;
    }
    u32 offset = scalar - 0x10000;
    writer_put(writer, static_cast<u16>(0xd800 | (offset >> 10)));
    writer_put(writer, static_cast<u16>(0xdc00 | (offset & 0x3ff)));
}

// UTF-8 `text` as UTF-16; `invalid` for ill-formed UTF-8 or a zero scalar
// (which would end the string early).
[[nodiscard]] Status writer_put_utf8(WideWriter& writer, Bytes text) {
    usize index = 0;
    while (index < text.count) {
        u32 scalar = 0;
        if (!decode_utf8(text, index, scalar) || scalar == 0) {
            return Status::invalid;
        }
        writer_put_scalar(writer, scalar);
    }
    return Status::ok;
}

void writer_put_repeated(WideWriter& writer, u16 unit, usize times) {
    for (usize i = 0; i < times; ++i) {
        writer_put(writer, unit);
    }
}

// ---- Paths ---------------------------------------------------------------

struct WidePath {
    u16 units[wide_path_units];
    usize count; // units before the terminator
};

enum class PathForm : u8 {
    verbatim, // absolute paths gain \\?\ or \\?\UNC\ (file APIs)
    plain,    // no prefix (CreateProcessW's application and directory)
};

[[nodiscard]] bool is_slash(u8 byte) {
    return byte == '/' || byte == '\\';
}

[[nodiscard]] bool is_drive_letter(u8 byte) {
    return (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z');
}

void path_put(WidePath& out, usize& written, u16 unit) {
    require(written + 1 < wide_path_units, MIR_SITE);
    out.units[written] = unit;
    written = written + 1;
}

// `limit` for a path of path_limit bytes or more, `invalid` for ill-formed
// UTF-8 or a zero byte, before any system call; `out` is unspecified then.
[[nodiscard]] Status wide_path(Bytes path, PathForm form, WidePath& out) {
    if (path.count >= path_limit) {
        return Status::limit;
    }
    usize written = 0;
    usize index = 0;
    if (form == PathForm::verbatim) {
        bool drive_absolute = path.count >= 3 && is_drive_letter(path[0]) && path[1] == ':' && is_slash(path[2]);
        bool double_slash = path.count >= 2 && is_slash(path[0]) && is_slash(path[1]);
        bool device_or_verbatim = double_slash && path.count >= 3 && (path[2] == '?' || path[2] == '.');
        if (drive_absolute || double_slash) {
            path_put(out, written, '\\');
            path_put(out, written, '\\');
            path_put(out, written, '?');
            path_put(out, written, '\\');
        }
        if (device_or_verbatim) {
            // Already \\?\ or \\.\: taken as written after the prefix test.
            written = 0;
        } else if (double_slash) {
            // \\server\share becomes \\?\UNC\server\share: the second slash
            // of the original supplies the separator after UNC.
            path_put(out, written, 'U');
            path_put(out, written, 'N');
            path_put(out, written, 'C');
            index = 1;
        }
    }
    while (index < path.count) {
        u32 scalar = 0;
        if (!decode_utf8(path, index, scalar) || scalar == 0) {
            return Status::invalid;
        }
        if (scalar == '/') {
            scalar = '\\';
        }
        if (scalar < 0x10000) {
            path_put(out, written, static_cast<u16>(scalar));
        } else {
            u32 offset = scalar - 0x10000;
            path_put(out, written, static_cast<u16>(0xd800 | (offset >> 10)));
            path_put(out, written, static_cast<u16>(0xdc00 | (offset & 0x3ff)));
        }
    }
    out.units[written] = 0;
    out.count = written;
    return Status::ok;
}

// ---- Listing -------------------------------------------------------------

// As in os_posix.cpp: names are packed into the caller's storage while they
// fit, and `required` counts every name seen.
struct ListingFill {
    ListingStorage storage;
    ListingCounts required;
    bool overflowed;
};

void listing_add(ListingFill& fill, Bytes name) {
    bool is_dot = name.count == 1 && name[0] == '.';
    bool is_dot_dot = name.count == 2 && name[0] == '.' && name[1] == '.';
    if (is_dot || is_dot_dot) {
        return;
    }
    usize used_names = fill.required.names;
    usize used_bytes = fill.required.name_bytes;
    bool fits = !fill.overflowed && used_names < fill.storage.names.count && name.count <= fill.storage.name_bytes.count - used_bytes;
    if (fits) {
        u8* destination = fill.storage.name_bytes.data + used_bytes;
        if (name.count != 0) {
            __builtin_memcpy(destination, name.data, name.count);
        }
        Bytes placed = {destination, name.count};
        fill.storage.names[used_names] = placed;
    } else {
        fill.overflowed = true;
    }
    Result<usize> bytes = add(used_bytes, name.count);
    require(bytes.status == Status::ok, MIR_SITE);
    fill.required.names = used_names + 1;
    fill.required.name_bytes = bytes.value;
}

void sift_down(Span<Bytes> names, usize root, usize end) {
    while (true) {
        usize child = 2 * root + 1;
        if (child >= end) {
            return;
        }
        usize larger = child;
        if (child + 1 < end && compare(names[child], names[child + 1]) < 0) {
            larger = child + 1;
        }
        if (compare(names[root], names[larger]) >= 0) {
            return;
        }
        Bytes held = names[root];
        names[root] = names[larger];
        names[larger] = held;
        root = larger;
    }
}

// In-place heap sort in ascending byte order, as on Linux and macOS.
void sort_names(Span<Bytes> names) {
    usize count = names.count;
    if (count < 2) {
        return;
    }
    for (usize start = count / 2; start > 0; --start) {
        sift_down(names, start - 1, count);
    }
    for (usize end = count - 1; end > 0; --end) {
        Bytes largest = names[0];
        names[0] = names[end];
        names[end] = largest;
        sift_down(names, 0, end);
    }
}

// ---- System constants ----------------------------------------------------

// Page size and allocation granularity, read once from GetSystemInfo. Racing
// first readers store the same values.
Atomic<u32> page_bytes_cache = {0};
Atomic<u32> granularity_cache = {0};

void read_system_info() {
    foreign::SystemInfo info = {};
    foreign::GetSystemInfo(&info);
    u32 page = load_field<u32>(info.bytes, os_facts::offset_system_info_dw_page_size);
    u32 granularity = load_field<u32>(info.bytes, os_facts::offset_system_info_dw_allocation_granularity);
    if (!is_power_of_two(page) || !is_power_of_two(granularity) || granularity < page) {
        trap(Fault::system, MIR_SITE);
    }
    granularity_cache.store(granularity, MemoryOrder::relaxed);
    page_bytes_cache.store(page, MemoryOrder::relaxed);
}

[[nodiscard]] usize allocation_granularity() {
    u32 cached = granularity_cache.load(MemoryOrder::relaxed);
    if (cached == 0) {
        read_system_info();
        cached = granularity_cache.load(MemoryOrder::relaxed);
    }
    return cached;
}

[[nodiscard]] bool is_page_aligned(const u8* address, usize bytes) {
    usize page = page_bytes();
    uptr start = reinterpret_cast<uptr>(address);
    return start % page == 0 && bytes % page == 0;
}

// The performance counter's frequency, constant from boot.
Atomic<u64> counter_frequency_cache = {0};

// floor(a * b / d) for a < d, without u128 division (which calls a runtime
// helper MIR does not link): the 128-bit product is divided by shifts and
// subtractions. a < d makes the high half smaller than d and the quotient
// fit in 64 bits.
[[nodiscard]] u64 multiply_divide_below(u64 a, u64 b, u64 d) {
    u128 product = static_cast<u128>(a) * static_cast<u128>(b);
    u64 high = static_cast<u64>(product >> 64);
    u64 low = static_cast<u64>(product);
    if (high == 0) {
        return low / d;
    }
    u64 remainder = high;
    u64 quotient = 0;
    for (u32 bit = 0; bit < 64; ++bit) {
        u64 carry = remainder >> 63;
        remainder = (remainder << 1) | (low >> 63);
        low = low << 1;
        quotient = quotient << 1;
        if (carry != 0 || remainder >= d) {
            remainder = remainder - d;
            quotient = quotient | 1;
        }
    }
    return quotient;
}

// 100-nanosecond intervals since 1601 as nanoseconds since 1970;
// `unsupported` beyond what i64 nanoseconds represent.
[[nodiscard]] Result<i64> windows_time_ns(i64 intervals) {
    Result<i64> since_1970 = sub(intervals, windows_epoch_intervals);
    if (since_1970.status != Status::ok) {
        return failure<i64>(Status::unsupported);
    }
    Result<i64> nanoseconds = mul(since_1970.value, static_cast<i64>(100));
    if (nanoseconds.status != Status::ok) {
        return failure<i64>(Status::unsupported);
    }
    return success(nanoseconds.value);
}

// ---- Threads and the parker ----------------------------------------------

// The start of one thread, in a page reserved by thread_start and released
// by the thread once it has copied the fields.
struct ThreadStart {
    ThreadEntry entry;
    void* context;
    usize record_bytes;
};

unsigned long MIR_WINAPI thread_trampoline(void* parameter) {
    ThreadStart* start = static_cast<ThreadStart*>(parameter);
    ThreadEntry entry = (*start).entry;
    void* context = (*start).context;
    usize record_bytes = (*start).record_bytes;
    Status released = release(static_cast<u8*>(parameter), record_bytes);
    if (released != Status::ok) {
        trap(Fault::system, MIR_SITE);
    }
    entry(context);
    return 0;
}

// Parker::storage holds the SRW lock, the condition variable and the 32-bit
// token, each at a 16-byte boundary.
constexpr usize parker_lock_offset = 0;
constexpr usize parker_condition_offset = 16;
constexpr usize parker_token_offset = 32;

static_assert(os_facts::size_srwlock <= parker_condition_offset - parker_lock_offset, "SRWLOCK fits its slot");
static_assert(os_facts::size_condition_variable <= parker_token_offset - parker_condition_offset, "CONDITION_VARIABLE fits its slot");
static_assert(parker_token_offset + sizeof(u32) <= sizeof(Parker), "a Parker holds a lock, a condition variable and a 32-bit token");

[[nodiscard]] foreign::SrwLock* parker_lock(Parker& parker) {
    return reinterpret_cast<foreign::SrwLock*>(parker.storage + parker_lock_offset);
}

[[nodiscard]] foreign::ConditionVariable* parker_condition(Parker& parker) {
    return reinterpret_cast<foreign::ConditionVariable*>(parker.storage + parker_condition_offset);
}

[[nodiscard]] u32 parker_token(const Parker& parker) {
    return load_field<u32>(parker.storage, parker_token_offset);
}

void parker_set_token(Parker& parker, u32 token) {
    store_field<u32>(parker.storage, parker_token_offset, token);
}

// Holds an SRW lock exclusively for the life of the scope.
struct HeldSrwLock {
    foreign::SrwLock* lock;

    explicit HeldSrwLock(foreign::SrwLock* held) : lock(held) {
        foreign::AcquireSRWLockExclusive(lock);
    }

    ~HeldSrwLock() {
        foreign::ReleaseSRWLockExclusive(lock);
    }

    HeldSrwLock(const HeldSrwLock&) = delete;
    HeldSrwLock& operator=(const HeldSrwLock&) = delete;
};

// ---- Processes -----------------------------------------------------------

// Serializes the window in which a spawn's inheritable handles exist, so
// that two concurrent spawns never pass each other's pipe ends to their
// children (CreateProcessW with bInheritHandles passes every inheritable
// handle of the process). SRWLOCK_INIT is all zero: constant-initialized.
foreign::SrwLock spawn_lock = {};

// The handles of the three child streams while a spawn is prepared, indexed
// 0 input, 1 output, 2 error.
struct ChildHandles {
    void* child[3];       // placed in STARTUPINFOW; null for none
    void* owned[3];       // inheritable handles this spawn made and closes after CreateProcessW
    void* parent_ends[3]; // pipe ends returned in Process; null for none
    void* null_device;    // NUL, opened once and inheritable; null for none
};

[[nodiscard]] ChildHandles child_handles_empty() {
    ChildHandles handles = {{nullptr, nullptr, nullptr}, {nullptr, nullptr, nullptr}, {nullptr, nullptr, nullptr}, nullptr};
    return handles;
}

void close_handle(void*& handle) {
    if (handle == nullptr || is_invalid_handle(handle)) {
        handle = nullptr;
        return;
    }
    int closed = foreign::CloseHandle(handle);
    (void)closed; // nothing to recover: the handle is gone
    handle = nullptr;
}

[[nodiscard]] Status duplicate_inheritable(void* source, void*& duplicate) {
    void* process = foreign::GetCurrentProcess();
    void* made = nullptr;
    if (foreign::DuplicateHandle(process, source, process, &made, 0, 1, os_facts::duplicate_same_access) == 0) {
        return last_status();
    }
    duplicate = made;
    return Status::ok;
}

[[nodiscard]] unsigned long std_handle_name(usize index) {
    if (index == 0) {
        return os_facts::std_input_handle;
    }
    if (index == 1) {
        return os_facts::std_output_handle;
    }
    return os_facts::std_error_handle;
}

// Prepares child stream `index` from `spec`. Handles already recorded stay
// recorded on failure, for the caller to close.
[[nodiscard]] Status child_handle_prepare(ChildHandles& handles, usize index, StreamSpec spec) {
    switch (spec.kind) {
    case StreamKind::inherit: {
        void* standard = foreign::GetStdHandle(std_handle_name(index));
        if (standard == nullptr || is_invalid_handle(standard)) {
            handles.child[index] = nullptr;
            return Status::ok;
        }
        void* duplicate = nullptr;
        Status duplicated = duplicate_inheritable(standard, duplicate);
        if (duplicated != Status::ok) {
            return duplicated;
        }
        handles.child[index] = duplicate;
        handles.owned[index] = duplicate;
        return Status::ok;
    }
    case StreamKind::null: {
        if (handles.null_device == nullptr) {
            const u16 null_name[] = {'N', 'U', 'L', 0};
            foreign::SecurityAttributes attributes = inheritable_attributes();
            unsigned long access = os_facts::generic_read | os_facts::generic_write;
            unsigned long share = os_facts::file_share_read | os_facts::file_share_write;
            void* opened = foreign::CreateFileW(null_name, access, share, &attributes, os_facts::open_existing, 0, nullptr);
            if (is_invalid_handle(opened)) {
                return last_status();
            }
            handles.null_device = opened;
        }
        handles.child[index] = handles.null_device;
        return Status::ok;
    }
    case StreamKind::pipe: {
        void* read_end = nullptr;
        void* write_end = nullptr;
        if (foreign::CreatePipe(&read_end, &write_end, nullptr, 0) == 0) {
            return last_status();
        }
        void* child_end = write_end;
        void* parent_end = read_end;
        if (index == 0) {
            child_end = read_end;
            parent_end = write_end;
        }
        handles.owned[index] = child_end;
        handles.parent_ends[index] = parent_end;
        if (foreign::SetHandleInformation(child_end, os_facts::handle_flag_inherit, os_facts::handle_flag_inherit) == 0) {
            return last_status();
        }
        handles.child[index] = child_end;
        return Status::ok;
    }
    case StreamKind::file: {
        if (spec.file.handle == file_closed) {
            return Status::invalid;
        }
        void* duplicate = nullptr;
        Status duplicated = duplicate_inheritable(handle_of(spec.file), duplicate);
        if (duplicated != Status::ok) {
            return duplicated;
        }
        handles.child[index] = duplicate;
        handles.owned[index] = duplicate;
        return Status::ok;
    }
    case StreamKind::merge_with_output:
        if (index != 2) {
            return Status::invalid;
        }
        handles.child[2] = handles.child[1];
        return Status::ok;
    default:
        break;
    }
    return Status::invalid;
}

void child_handles_close_child_side(ChildHandles& handles) {
    for (usize i = 0; i < 3; ++i) {
        close_handle(handles.owned[i]);
        handles.child[i] = nullptr;
    }
    close_handle(handles.null_device);
}

void child_handles_close_parent_side(ChildHandles& handles) {
    for (usize i = 0; i < 3; ++i) {
        close_handle(handles.parent_ends[i]);
    }
}

[[nodiscard]] bool needs_quotes(Bytes argument) {
    if (argument.count == 0) {
        return true;
    }
    for (usize i = 0; i < argument.count; ++i) {
        u8 byte = argument[i];
        if (byte == ' ' || byte == '\t' || byte == '"') {
            return true;
        }
    }
    return false;
}

// One argument by the Microsoft C runtime's rules, which the entry's own
// parser inverts: an argument that is empty or holds a space, tab or quote
// is quoted; inside quotes a run of n backslashes is doubled (2n) only
// before a quote, which is then escaped (2n + 1 and the quote), and before
// the closing quote; elsewhere backslashes are literal.
[[nodiscard]] Status put_argument(WideWriter& writer, Bytes argument) {
    if (!needs_quotes(argument)) {
        return writer_put_utf8(writer, argument);
    }
    writer_put(writer, '"');
    usize index = 0;
    usize backslashes = 0;
    while (index < argument.count) {
        u8 byte = argument[index];
        if (byte == '\\') {
            backslashes = backslashes + 1;
            index = index + 1;
            continue;
        }
        if (byte == '"') {
            writer_put_repeated(writer, '\\', 2 * backslashes + 1);
            writer_put(writer, '"');
            backslashes = 0;
            index = index + 1;
            continue;
        }
        writer_put_repeated(writer, '\\', backslashes);
        backslashes = 0;
        u32 scalar = 0;
        if (!decode_utf8(argument, index, scalar) || scalar == 0) {
            return Status::invalid;
        }
        writer_put_scalar(writer, scalar);
    }
    writer_put_repeated(writer, '\\', 2 * backslashes);
    writer_put(writer, '"');
    return Status::ok;
}

// The command line: the program quoted whole (argv[0] is parsed without
// escapes, and a Windows path holds no quote), then each argument after a
// space, then the terminator.
[[nodiscard]] Status put_command_line(WideWriter& writer, const Command& command) {
    for (usize i = 0; i < command.program.count; ++i) {
        if (command.program[i] == '"') {
            return Status::invalid;
        }
    }
    writer_put(writer, '"');
    Status status = writer_put_utf8(writer, command.program);
    if (status != Status::ok) {
        return status;
    }
    writer_put(writer, '"');
    for (usize i = 0; i < command.arguments.count; ++i) {
        writer_put(writer, ' ');
        status = put_argument(writer, command.arguments[i]);
        if (status != Status::ok) {
            return status;
        }
    }
    writer_put(writer, 0);
    return Status::ok;
}

// "NAME=value" with a non-empty name.
[[nodiscard]] bool is_environment_entry(Bytes entry) {
    for (usize i = 1; i < entry.count; ++i) {
        if (entry[i] == '=') {
            return true;
        }
    }
    return false;
}

// The CREATE_UNICODE_ENVIRONMENT block: each entry and its terminator, then
// one more terminator (two when there is no entry).
[[nodiscard]] Status put_environment_block(WideWriter& writer, Span<const Bytes> environment) {
    for (usize i = 0; i < environment.count; ++i) {
        Bytes entry = environment[i];
        if (!is_environment_entry(entry)) {
            return Status::invalid;
        }
        Status status = writer_put_utf8(writer, entry);
        if (status != Status::ok) {
            return status;
        }
        writer_put(writer, 0);
    }
    if (environment.count == 0) {
        writer_put(writer, 0);
    }
    writer_put(writer, 0);
    return Status::ok;
}

// The command line and environment block, in one reservation owned by
// spawn and released before it returns.
struct SpawnText {
    u8* base;
    usize bytes;
    u16* command_line;
    u16* environment;
};

[[nodiscard]] Status spawn_text_build(const Command& command, SpawnText& text) {
    WideWriter line_count = {nullptr, 0, 0};
    Status status = put_command_line(line_count, command);
    if (status != Status::ok) {
        return status;
    }
    if (line_count.count > command_line_units) {
        return Status::limit;
    }
    WideWriter environment_count = {nullptr, 0, 0};
    status = put_environment_block(environment_count, command.environment);
    if (status != Status::ok) {
        return status;
    }
    Result<usize> units = add(line_count.count, environment_count.count);
    if (units.status != Status::ok) {
        return Status::limit;
    }
    Result<usize> bytes = mul(units.value, sizeof(u16));
    if (bytes.status != Status::ok) {
        return Status::limit;
    }
    Result<usize> reservation = align_up(bytes.value, page_bytes());
    if (reservation.status != Status::ok) {
        return Status::limit;
    }
    Result<u8*> base = reserve(reservation.value);
    if (base.status != Status::ok) {
        return base.status;
    }
    Status committed = commit(base.value, reservation.value);
    if (committed != Status::ok) {
        Status released = release(base.value, reservation.value);
        if (released != Status::ok) {
            trap(Fault::system, MIR_SITE);
        }
        return committed;
    }
    u16* line = reinterpret_cast<u16*>(base.value);
    u16* block = line + line_count.count;
    WideWriter line_writer = {line, 0, line_count.count};
    WideWriter block_writer = {block, 0, environment_count.count};
    // The text was validated by the counting pass; writing cannot fail.
    Status line_written = put_command_line(line_writer, command);
    Status block_written = put_environment_block(block_writer, command.environment);
    require(line_written == Status::ok && block_written == Status::ok, MIR_SITE);
    text.base = base.value;
    text.bytes = reservation.value;
    text.command_line = line;
    text.environment = block;
    return Status::ok;
}

void spawn_text_release(SpawnText& text) {
    if (text.base == nullptr) {
        return;
    }
    Status released = release(text.base, text.bytes);
    if (released != Status::ok) {
        trap(Fault::system, MIR_SITE);
    }
    text.base = nullptr;
    text.bytes = 0;
}

[[nodiscard]] File file_or_closed(void* handle) {
    if (handle == nullptr) {
        return closed_file();
    }
    return file_of(handle);
}

[[nodiscard]] Process empty_process() {
    Process process = {0, 0, closed_file(), closed_file(), closed_file()};
    return process;
}

// WriteFile of all of `bytes` to a synchronous handle at its position (a
// pipe or a standard stream).
[[nodiscard]] Status write_handle(void* handle, Bytes bytes) {
    usize written = 0;
    while (written < bytes.count) {
        usize remaining = bytes.count - written;
        unsigned long request = io_chunk_bytes;
        if (remaining < io_chunk_bytes) {
            request = static_cast<unsigned long>(remaining);
        }
        unsigned long transferred = 0;
        if (foreign::WriteFile(handle, bytes.data + written, request, &transferred, nullptr) == 0) {
            return last_status();
        }
        if (transferred == 0) {
            return Status::io;
        }
        written = written + transferred;
    }
    return Status::ok;
}

[[nodiscard]] Status write_standard(unsigned long which, Bytes bytes) {
    void* handle = foreign::GetStdHandle(which);
    if (handle == nullptr || is_invalid_handle(handle)) {
        return Status::invalid;
    }
    return write_handle(handle, bytes);
}

[[nodiscard]] Mapping empty_mapping() {
    Mapping mapping = {{nullptr, 0}, 0, 0, 0};
    return mapping;
}

[[nodiscard]] FileFacts empty_facts() {
    FileFacts none = {FileKind::other, 0, {0, 0}, 0, 0};
    return none;
}

} // namespace

// ---- Address space -------------------------------------------------------

usize page_bytes() {
    u32 cached = page_bytes_cache.load(MemoryOrder::relaxed);
    if (cached == 0) {
        read_system_info();
        cached = page_bytes_cache.load(MemoryOrder::relaxed);
    }
    return cached;
}

Result<u8*> reserve(usize bytes) {
    require(bytes != 0 && bytes % page_bytes() == 0, MIR_SITE);
    void* address = foreign::VirtualAlloc(nullptr, bytes, os_facts::mem_reserve, os_facts::page_noaccess);
    if (address == nullptr) {
        return failure<u8*>(Status::limit);
    }
    return success(static_cast<u8*>(address));
}

Status commit(u8* address, usize bytes) {
    require(is_page_aligned(address, bytes), MIR_SITE);
    void* committed = foreign::VirtualAlloc(address, bytes, os_facts::mem_commit, os_facts::page_readwrite);
    if (committed == nullptr) {
        return last_status();
    }
    return Status::ok;
}

Status decommit(u8* address, usize bytes) {
    require(is_page_aligned(address, bytes), MIR_SITE);
    // MEM_DECOMMIT frees the pages and their commit charge; a later
    // MEM_COMMIT maps fresh zero pages.
    if (foreign::VirtualFree(address, bytes, os_facts::mem_decommit) == 0) {
        return last_status();
    }
    return Status::ok;
}

Status release(u8* address, usize bytes) {
    require(is_page_aligned(address, bytes), MIR_SITE);
    // MEM_RELEASE takes the size 0 and frees the whole reservation.
    if (foreign::VirtualFree(address, 0, os_facts::mem_release) == 0) {
        return last_status();
    }
    return Status::ok;
}

// ---- Files ---------------------------------------------------------------

Result<File> open(Bytes path, OpenMode mode) {
    WidePath wide;
    Status converted = wide_path(path, PathForm::verbatim, wide);
    if (converted != Status::ok) {
        return failure<File>(converted, closed_file());
    }
    unsigned long access = 0;
    unsigned long disposition = 0;
    switch (mode) {
    case OpenMode::read:
        access = os_facts::generic_read;
        disposition = os_facts::open_existing;
        break;
    case OpenMode::create_new:
        access = os_facts::generic_read | os_facts::generic_write;
        disposition = os_facts::create_new;
        break;
    case OpenMode::append:
        // FILE_APPEND_DATA without FILE_WRITE_DATA: every write goes to the
        // end of the file.
        access = os_facts::generic_read | os_facts::file_append_data;
        disposition = os_facts::open_always;
        break;
    case OpenMode::read_write:
        access = os_facts::generic_read | os_facts::generic_write;
        disposition = os_facts::open_always;
        break;
    default:
        return failure<File>(Status::invalid, closed_file());
    }
    unsigned long share = os_facts::file_share_read | os_facts::file_share_write | os_facts::file_share_delete;
    void* handle = foreign::CreateFileW(wide.units, access, share, nullptr, disposition, os_facts::file_attribute_normal, nullptr);
    if (is_invalid_handle(handle)) {
        return failure<File>(last_status(), closed_file());
    }
    return success(file_of(handle));
}

Status close(File& file) {
    if (file.handle == file_closed) {
        return Status::invalid;
    }
    void* handle = handle_of(file);
    file = closed_file();
    if (foreign::CloseHandle(handle) == 0) {
        return last_status();
    }
    return Status::ok;
}

Result<usize> read_at(File file, u64 offset, MutableBytes into) {
    if (file.handle == file_closed) {
        return failure<usize>(Status::invalid);
    }
    Result<u64> end = add(offset, static_cast<u64>(into.count));
    if (end.status != Status::ok || end.value > max_file_offset) {
        return failure<usize>(Status::invalid);
    }
    usize total = 0;
    while (total < into.count) {
        usize remaining = into.count - total;
        unsigned long request = io_chunk_bytes;
        if (remaining < io_chunk_bytes) {
            request = static_cast<unsigned long>(remaining);
        }
        foreign::Overlapped overlapped = overlapped_at_offset(offset + total);
        unsigned long transferred = 0;
        if (foreign::ReadFile(handle_of(file), into.data + total, request, &transferred, &overlapped) == 0) {
            unsigned long error = foreign::GetLastError();
            if (error == os_facts::error_handle_eof) {
                break;
            }
            return failure<usize>(status_from_error(error));
        }
        if (transferred == 0) {
            break;
        }
        total = total + transferred;
    }
    return success(total);
}

Status write_at(File file, u64 offset, Bytes bytes) {
    if (file.handle == file_closed) {
        return Status::invalid;
    }
    Result<u64> end = add(offset, static_cast<u64>(bytes.count));
    if (end.status != Status::ok || end.value > max_file_offset) {
        return Status::invalid;
    }
    usize written = 0;
    while (written < bytes.count) {
        usize remaining = bytes.count - written;
        unsigned long request = io_chunk_bytes;
        if (remaining < io_chunk_bytes) {
            request = static_cast<unsigned long>(remaining);
        }
        foreign::Overlapped overlapped = overlapped_at_offset(offset + written);
        unsigned long transferred = 0;
        if (foreign::WriteFile(handle_of(file), bytes.data + written, request, &transferred, &overlapped) == 0) {
            return last_status();
        }
        if (transferred == 0) {
            return Status::io;
        }
        written = written + transferred;
    }
    return Status::ok;
}

Status append(File file, Bytes bytes) {
    if (file.handle == file_closed) {
        return Status::invalid;
    }
    usize written = 0;
    while (written < bytes.count) {
        usize remaining = bytes.count - written;
        unsigned long request = io_chunk_bytes;
        if (remaining < io_chunk_bytes) {
            request = static_cast<unsigned long>(remaining);
        }
        // Offset and OffsetHigh both 0xffffffff: write at the end of file.
        foreign::Overlapped overlapped = overlapped_at(0xffffffffUL, 0xffffffffUL);
        unsigned long transferred = 0;
        if (foreign::WriteFile(handle_of(file), bytes.data + written, request, &transferred, &overlapped) == 0) {
            return last_status();
        }
        if (transferred == 0) {
            return Status::io;
        }
        written = written + transferred;
    }
    return Status::ok;
}

Result<u64> size(File file) {
    if (file.handle == file_closed) {
        return failure<u64>(Status::invalid);
    }
    foreign::LargeInteger bytes = {};
    if (foreign::GetFileSizeEx(handle_of(file), &bytes) == 0) {
        return failure<u64>(last_status());
    }
    i64 value = load_field<i64>(bytes.bytes, 0);
    return success(static_cast<u64>(value));
}

Status sync(File file) {
    if (file.handle == file_closed) {
        return Status::invalid;
    }
    if (foreign::FlushFileBuffers(handle_of(file)) == 0) {
        return last_status();
    }
    return Status::ok;
}

Status sync_directory(Bytes path) {
    WidePath wide;
    Status converted = wide_path(path, PathForm::verbatim, wide);
    if (converted != Status::ok) {
        return converted;
    }
    // A directory opens only with backup semantics; FlushFileBuffers needs
    // write access to it.
    unsigned long access = os_facts::generic_read | os_facts::generic_write;
    unsigned long share = os_facts::file_share_read | os_facts::file_share_write | os_facts::file_share_delete;
    void* handle = foreign::CreateFileW(wide.units, access, share, nullptr, os_facts::open_existing, os_facts::file_flag_backup_semantics, nullptr);
    if (is_invalid_handle(handle)) {
        return last_status();
    }
    Status status = Status::ok;
    if (foreign::FlushFileBuffers(handle) == 0) {
        status = last_status();
    }
    close_handle(handle);
    return status;
}

Status rename_replace(Bytes from, Bytes to) {
    WidePath from_wide;
    WidePath to_wide;
    Status converted = wide_path(from, PathForm::verbatim, from_wide);
    if (converted == Status::ok) {
        converted = wide_path(to, PathForm::verbatim, to_wide);
    }
    if (converted != Status::ok) {
        return converted;
    }
    unsigned long flags = os_facts::movefile_replace_existing | os_facts::movefile_write_through;
    if (foreign::MoveFileExW(from_wide.units, to_wide.units, flags) == 0) {
        return last_status();
    }
    return Status::ok;
}

Status remove(Bytes path) {
    WidePath wide;
    Status converted = wide_path(path, PathForm::verbatim, wide);
    if (converted != Status::ok) {
        return converted;
    }
    // A directory, or a directory link, goes by RemoveDirectoryW; anything
    // else by DeleteFileW.
    unsigned long attributes = foreign::GetFileAttributesW(wide.units);
    if (attributes == os_facts::invalid_file_attributes) {
        return last_status();
    }
    int removed = 0;
    if ((attributes & os_facts::file_attribute_directory) != 0) {
        removed = foreign::RemoveDirectoryW(wide.units);
    } else {
        removed = foreign::DeleteFileW(wide.units);
    }
    if (removed == 0) {
        return last_status();
    }
    return Status::ok;
}

Status make_directory(Bytes path) {
    WidePath wide;
    Status converted = wide_path(path, PathForm::verbatim, wide);
    if (converted != Status::ok) {
        return converted;
    }
    if (foreign::CreateDirectoryW(wide.units, nullptr) == 0) {
        return last_status();
    }
    return Status::ok;
}

Result<FileFacts> facts(Bytes path) {
    FileFacts none = empty_facts();
    WidePath wide;
    Status converted = wide_path(path, PathForm::verbatim, wide);
    if (converted != Status::ok) {
        return failure<FileFacts>(converted, none);
    }
    // Backup semantics open directories; open-reparse-point describes a link
    // instead of following it.
    unsigned long share = os_facts::file_share_read | os_facts::file_share_write | os_facts::file_share_delete;
    unsigned long flags = os_facts::file_flag_backup_semantics | os_facts::file_flag_open_reparse_point;
    void* handle = foreign::CreateFileW(wide.units, os_facts::file_read_attributes, share, nullptr, os_facts::open_existing, flags, nullptr);
    if (is_invalid_handle(handle)) {
        return failure<FileFacts>(last_status(), none);
    }
    foreign::ByHandleFileInformation information = {};
    foreign::FileBasicInfo basic = {};
    foreign::FileAttributeTagInfo tag = {};
    Status status = Status::ok;
    if (foreign::GetFileInformationByHandle(handle, &information) == 0) {
        status = last_status();
    }
    if (status == Status::ok && foreign::GetFileInformationByHandleEx(handle, os_facts::file_basic_info_class, &basic, static_cast<unsigned long>(sizeof basic)) == 0) {
        status = last_status();
    }
    u32 attributes = load_field<u32>(information.bytes, os_facts::offset_by_handle_file_information_dw_file_attributes);
    bool is_reparse_point = (attributes & os_facts::file_attribute_reparse_point) != 0;
    if (status == Status::ok && is_reparse_point && foreign::GetFileInformationByHandleEx(handle, os_facts::file_attribute_tag_info_class, &tag, static_cast<unsigned long>(sizeof tag)) == 0) {
        status = last_status();
    }
    close_handle(handle);
    if (status != Status::ok) {
        return failure<FileFacts>(status, none);
    }

    FileKind kind = FileKind::file;
    if ((attributes & os_facts::file_attribute_directory) != 0) {
        kind = FileKind::directory;
    }
    if (is_reparse_point) {
        // Symbolic links and junctions are links; other reparse points
        // (deduplicated or cloud files) are what their attributes say.
        u32 reparse_tag = load_field<u32>(tag.bytes, os_facts::offset_file_attribute_tag_info_reparse_tag);
        if (reparse_tag == os_facts::io_reparse_tag_symlink || reparse_tag == os_facts::io_reparse_tag_mount_point) {
            kind = FileKind::link;
        }
    }
    u32 size_high = load_field<u32>(information.bytes, os_facts::offset_by_handle_file_information_n_file_size_high);
    u32 size_low = load_field<u32>(information.bytes, os_facts::offset_by_handle_file_information_n_file_size_low);
    u32 volume = load_field<u32>(information.bytes, os_facts::offset_by_handle_file_information_dw_volume_serial_number);
    u32 index_high = load_field<u32>(information.bytes, os_facts::offset_by_handle_file_information_n_file_index_high);
    u32 index_low = load_field<u32>(information.bytes, os_facts::offset_by_handle_file_information_n_file_index_low);
    i64 last_write = load_field<i64>(basic.bytes, os_facts::offset_file_basic_info_last_write_time);
    i64 change = load_field<i64>(basic.bytes, os_facts::offset_file_basic_info_change_time);
    Result<i64> modified = windows_time_ns(last_write);
    Result<i64> changed = windows_time_ns(change);
    if (modified.status != Status::ok || changed.status != Status::ok) {
        return failure<FileFacts>(Status::unsupported, none);
    }
    u64 bytes = (static_cast<u64>(size_high) << 32) | static_cast<u64>(size_low);
    u64 node = (static_cast<u64>(index_high) << 32) | static_cast<u64>(index_low);
    FileIdentity identity = {static_cast<u64>(volume), node};
    FileFacts described = {kind, bytes, identity, modified.value, changed.value};
    return success(described);
}

Result<ListingCounts> list_directory(Bytes path, ListingStorage storage) {
    ListingCounts none = {0, 0};
    WidePath pattern;
    Status converted = wide_path(path, PathForm::verbatim, pattern);
    if (converted != Status::ok) {
        return failure<ListingCounts>(converted, none);
    }
    // path\* ; wide_path_units leaves room for the two units.
    usize written = pattern.count;
    if (written == 0 || pattern.units[written - 1] != '\\') {
        path_put(pattern, written, '\\');
    }
    path_put(pattern, written, '*');
    pattern.units[written] = 0;
    pattern.count = written;

    foreign::Win32FindDataW data = {};
    void* find = foreign::FindFirstFileExW(pattern.units, os_facts::find_ex_info_basic, &data, os_facts::find_ex_search_name_match, nullptr, os_facts::find_first_ex_large_fetch);
    if (is_invalid_handle(find)) {
        return failure<ListingCounts>(last_status(), none);
    }
    ListingFill fill = {storage, {0, 0}, false};
    Status status = Status::ok;
    while (true) {
        // cFileName: at most MAX_PATH units, zero-terminated.
        u16 name_units[os_facts::units_win32_find_dataw_c_file_name];
        __builtin_memcpy(name_units, data.bytes + os_facts::offset_win32_find_dataw_c_file_name, sizeof name_units);
        usize length = 0;
        while (length < os_facts::units_win32_find_dataw_c_file_name && name_units[length] != 0) {
            length = length + 1;
        }
        // Each unit is at most 3 UTF-8 bytes (a pair of units, 4).
        u8 name_bytes[3 * os_facts::units_win32_find_dataw_c_file_name];
        MutableBytes name_storage = {name_bytes, sizeof name_bytes};
        Result<usize> narrowed = narrow_into(name_units, length, name_storage);
        if (narrowed.status != Status::ok) {
            status = Status::unsupported;
            break;
        }
        Bytes name = {name_bytes, narrowed.value};
        listing_add(fill, name);
        if (foreign::FindNextFileW(find, &data) == 0) {
            unsigned long error = foreign::GetLastError();
            if (error != os_facts::error_no_more_files) {
                status = status_from_error(error);
            }
            break;
        }
    }
    int closed = foreign::FindClose(find);
    (void)closed; // a search handle has nothing to flush
    if (status != Status::ok) {
        return failure<ListingCounts>(status, none);
    }
    if (fill.overflowed) {
        return failure<ListingCounts>(Status::limit, fill.required);
    }
    Span<Bytes> filled = {fill.storage.names.data, fill.required.names};
    sort_names(filled);
    return success(fill.required);
}

Result<Mapping> map_read(File file, u64 offset, usize length) {
    Mapping empty = empty_mapping();
    if (file.handle == file_closed) {
        return failure<Mapping>(Status::invalid, empty);
    }
    if (length == 0) {
        return success(empty);
    }
    Result<u64> file_bytes = size(file);
    if (file_bytes.status != Status::ok) {
        return failure<Mapping>(file_bytes.status, empty);
    }
    Result<u64> end = add(offset, static_cast<u64>(length));
    if (end.status != Status::ok || end.value > file_bytes.value) {
        return failure<Mapping>(Status::invalid, empty);
    }
    // Views start at the 64 KiB allocation granularity, not the page.
    usize granularity = allocation_granularity();
    u64 aligned_offset = offset - offset % granularity;
    usize lead = static_cast<usize>(offset - aligned_offset);
    Result<usize> span = add(lead, length);
    if (span.status != Status::ok) {
        return failure<Mapping>(Status::limit, empty);
    }
    void* section = foreign::CreateFileMappingW(handle_of(file), nullptr, os_facts::page_readonly, 0, 0, nullptr);
    if (section == nullptr) {
        return failure<Mapping>(last_status(), empty);
    }
    unsigned long offset_high = static_cast<unsigned long>(aligned_offset >> 32);
    unsigned long offset_low = static_cast<unsigned long>(aligned_offset & 0xffffffffULL);
    void* view = foreign::MapViewOfFile(section, os_facts::file_map_read, offset_high, offset_low, span.value);
    if (view == nullptr) {
        Status status = last_status();
        close_handle(section);
        return failure<Mapping>(status, empty);
    }
    const u8* first = static_cast<const u8*>(view) + lead;
    Mapping mapping = {{first, length}, reinterpret_cast<uptr>(view), span.value, reinterpret_cast<isize>(section)};
    return success(mapping);
}

Status unmap(Mapping& mapping) {
    if (mapping.span == 0) {
        mapping = empty_mapping();
        return Status::ok;
    }
    void* view = reinterpret_cast<void*>(mapping.base);
    void* section = reinterpret_cast<void*>(mapping.section);
    mapping = empty_mapping();
    Status status = Status::ok;
    if (foreign::UnmapViewOfFile(view) == 0) {
        status = last_status();
    }
    close_handle(section);
    return status;
}

Status lock(File file, LockKind kind, LockWait wait) {
    if (file.handle == file_closed) {
        return Status::invalid;
    }
    unsigned long flags = 0;
    if (kind == LockKind::exclusive) {
        flags = flags | os_facts::lockfile_exclusive_lock;
    }
    if (wait == LockWait::try_only) {
        flags = flags | os_facts::lockfile_fail_immediately;
    }
    foreign::Overlapped overlapped = overlapped_at(lock_offset_low, lock_offset_high);
    if (foreign::LockFileEx(handle_of(file), flags, 0, 1, 0, &overlapped) == 0) {
        return last_status();
    }
    return Status::ok;
}

Status unlock(File file) {
    if (file.handle == file_closed) {
        return Status::invalid;
    }
    foreign::Overlapped overlapped = overlapped_at(lock_offset_low, lock_offset_high);
    if (foreign::UnlockFileEx(handle_of(file), 0, 1, 0, &overlapped) == 0) {
        return last_status();
    }
    return Status::ok;
}

// ---- Threads -------------------------------------------------------------

Result<Thread> thread_start(ThreadEntry entry, void* context, usize stack_bytes) {
    Thread none = {0};
    usize page = page_bytes();
    Result<usize> stack = align_up(maximum(stack_bytes, minimum_stack_bytes), page);
    if (stack.status != Status::ok) {
        return failure<Thread>(Status::limit, none);
    }
    Result<u8*> record = reserve(page);
    if (record.status != Status::ok) {
        return failure<Thread>(Status::limit, none);
    }
    if (commit(record.value, page) != Status::ok) {
        Status released = release(record.value, page);
        if (released != Status::ok) {
            trap(Fault::system, MIR_SITE);
        }
        return failure<Thread>(Status::limit, none);
    }
    ThreadStart* start = reinterpret_cast<ThreadStart*>(record.value);
    (*start).entry = entry;
    (*start).context = context;
    (*start).record_bytes = page;
    // Creation flags 0: the stack size is committed at creation.
    void* handle = foreign::CreateThread(nullptr, stack.value, thread_trampoline, start, 0, nullptr);
    if (handle == nullptr) {
        Status released = release(record.value, page);
        if (released != Status::ok) {
            trap(Fault::system, MIR_SITE);
        }
        return failure<Thread>(Status::limit, none);
    }
    Thread thread = {reinterpret_cast<uptr>(handle)};
    return success(thread);
}

Status thread_join(Thread& thread) {
    if (thread.handle == 0) {
        return Status::invalid;
    }
    void* handle = reinterpret_cast<void*>(thread.handle);
    if (foreign::WaitForSingleObject(handle, os_facts::infinite) != os_facts::wait_object_0) {
        return last_status();
    }
    close_handle(handle);
    thread.handle = 0;
    return Status::ok;
}

u32 processor_count() {
    unsigned long long process_mask = 0;
    unsigned long long system_mask = 0;
    if (foreign::GetProcessAffinityMask(foreign::GetCurrentProcess(), &process_mask, &system_mask) == 0) {
        return 1;
    }
    u32 count = population(process_mask);
    return maximum(count, static_cast<u32>(1));
}

// ---- Parker --------------------------------------------------------------

Status parker_init(Parker& parker) {
    foreign::InitializeSRWLock(parker_lock(parker));
    foreign::InitializeConditionVariable(parker_condition(parker));
    parker_set_token(parker, 0);
    return Status::ok;
}

void parker_destroy(Parker& parker) {
    // An SRW lock and a condition variable hold no system resource.
    (void)parker;
}

void park(Parker& parker) {
    HeldSrwLock held(parker_lock(parker));
    while (parker_token(parker) == 0) {
        if (foreign::SleepConditionVariableSRW(parker_condition(parker), held.lock, os_facts::infinite, 0) == 0) {
            trap(Fault::system, MIR_SITE);
        }
    }
    parker_set_token(parker, 0);
}

void unpark(Parker& parker) {
    HeldSrwLock held(parker_lock(parker));
    parker_set_token(parker, 1);
    foreign::WakeConditionVariable(parker_condition(parker));
}

// ---- Time ----------------------------------------------------------------

u64 monotonic_ns() {
    u64 frequency = counter_frequency_cache.load(MemoryOrder::relaxed);
    if (frequency == 0) {
        foreign::LargeInteger reported = {};
        if (foreign::QueryPerformanceFrequency(&reported) == 0) {
            trap(Fault::system, MIR_SITE);
        }
        i64 value = load_field<i64>(reported.bytes, 0);
        if (value <= 0) {
            trap(Fault::system, MIR_SITE);
        }
        frequency = static_cast<u64>(value);
        counter_frequency_cache.store(frequency, MemoryOrder::relaxed);
    }
    foreign::LargeInteger counter = {};
    if (foreign::QueryPerformanceCounter(&counter) == 0) {
        trap(Fault::system, MIR_SITE);
    }
    u64 ticks = static_cast<u64>(load_field<i64>(counter.bytes, 0));
    // ticks * 10^9 / frequency without overflow: whole seconds, then the
    // remainder's share of a second.
    u64 seconds = ticks / frequency;
    u64 remainder = ticks % frequency;
    u64 fraction = multiply_divide_below(remainder, nanoseconds_per_second, frequency);
    return seconds * nanoseconds_per_second + fraction;
}

// ---- Processes -----------------------------------------------------------

Result<Process> spawn(const Command& command) {
    Process failed = empty_process();
    if (command.program.count == 0) {
        return failure<Process>(Status::invalid, failed);
    }
    WidePath program;
    Status status = wide_path(command.program, PathForm::plain, program);
    if (status != Status::ok) {
        return failure<Process>(status, failed);
    }
    WidePath directory;
    bool has_directory = command.working_directory.count != 0;
    if (has_directory) {
        status = wide_path(command.working_directory, PathForm::plain, directory);
        if (status != Status::ok) {
            return failure<Process>(status, failed);
        }
    }
    SpawnText text = {nullptr, 0, nullptr, nullptr};
    status = spawn_text_build(command, text);
    if (status != Status::ok) {
        return failure<Process>(status, failed);
    }

    ChildHandles handles = child_handles_empty();
    foreign::ProcessInformation information = {};
    {
        HeldSrwLock held(&spawn_lock);
        status = child_handle_prepare(handles, 0, command.input);
        if (status == Status::ok) {
            status = child_handle_prepare(handles, 1, command.output);
        }
        if (status == Status::ok) {
            status = child_handle_prepare(handles, 2, command.error);
        }
        if (status == Status::ok) {
            foreign::StartupInfoW startup = {};
            store_field<u32>(startup.bytes, os_facts::offset_startupinfow_cb, static_cast<u32>(os_facts::size_startupinfow));
            store_field<u32>(startup.bytes, os_facts::offset_startupinfow_dw_flags, os_facts::startf_usestdhandles);
            store_field<void*>(startup.bytes, os_facts::offset_startupinfow_h_std_input, handles.child[0]);
            store_field<void*>(startup.bytes, os_facts::offset_startupinfow_h_std_output, handles.child[1]);
            store_field<void*>(startup.bytes, os_facts::offset_startupinfow_h_std_error, handles.child[2]);
            const u16* directory_units = nullptr;
            if (has_directory) {
                directory_units = directory.units;
            }
            int created = foreign::CreateProcessW(program.units, text.command_line, nullptr, nullptr, 1, os_facts::create_unicode_environment, text.environment, directory_units, &startup, &information);
            if (created == 0) {
                status = last_status();
            }
        }
        child_handles_close_child_side(handles);
    }
    spawn_text_release(text);
    if (status != Status::ok) {
        child_handles_close_parent_side(handles);
        return failure<Process>(status, failed);
    }
    void* thread = load_field<void*>(information.bytes, os_facts::offset_process_information_h_thread);
    close_handle(thread);
    void* process_handle = load_field<void*>(information.bytes, os_facts::offset_process_information_h_process);
    u32 process_id = load_field<u32>(information.bytes, os_facts::offset_process_information_dw_process_id);
    Process process = {reinterpret_cast<uptr>(process_handle), static_cast<i64>(process_id), file_or_closed(handles.parent_ends[0]), file_or_closed(handles.parent_ends[1]), file_or_closed(handles.parent_ends[2])};
    return success(process);
}

Result<Exit> wait(Process& process) {
    Exit none = {ExitKind::code, 0};
    if (process.handle == 0) {
        return failure<Exit>(Status::invalid, none);
    }
    void* handle = reinterpret_cast<void*>(process.handle);
    if (foreign::WaitForSingleObject(handle, os_facts::infinite) != os_facts::wait_object_0) {
        return failure<Exit>(last_status(), none);
    }
    unsigned long code = 0;
    if (foreign::GetExitCodeProcess(handle, &code) == 0) {
        return failure<Exit>(last_status(), none);
    }
    close_handle(handle);
    process.handle = 0;
    // A DWORD exit code; values above 2^31 (NTSTATUS crash codes) read as
    // negative.
    Exit ended = {ExitKind::code, static_cast<i32>(static_cast<u32>(code))};
    return success(ended);
}

Status kill(const Process& process) {
    if (process.handle == 0) {
        return Status::invalid;
    }
    if (foreign::TerminateProcess(reinterpret_cast<void*>(process.handle), killed_exit_code) == 0) {
        return last_status();
    }
    return Status::ok;
}

Result<usize> pipe_read(File pipe, MutableBytes into) {
    if (pipe.handle == file_closed) {
        return failure<usize>(Status::invalid);
    }
    if (into.count == 0) {
        return success(usize{0});
    }
    unsigned long request = io_chunk_bytes;
    if (into.count < io_chunk_bytes) {
        request = static_cast<unsigned long>(into.count);
    }
    unsigned long transferred = 0;
    if (foreign::ReadFile(handle_of(pipe), into.data, request, &transferred, nullptr) == 0) {
        unsigned long error = foreign::GetLastError();
        // The write end closed: the end of the stream.
        if (error == os_facts::error_broken_pipe || error == os_facts::error_handle_eof) {
            return success(usize{0});
        }
        return failure<usize>(status_from_error(error));
    }
    return success(static_cast<usize>(transferred));
}

Status pipe_write(File pipe, Bytes bytes) {
    if (pipe.handle == file_closed) {
        return Status::invalid;
    }
    return write_handle(handle_of(pipe), bytes);
}

// ---- Process state -------------------------------------------------------

Result<usize> environment(Bytes name, MutableBytes storage) {
    // A name is non-empty and holds neither '=' nor a zero byte; anything
    // else names no variable and is `invalid`, as is a name of path_limit
    // bytes or more.
    if (name.count == 0 || name.count >= path_limit) {
        return failure<usize>(Status::invalid);
    }
    for (usize i = 0; i < name.count; ++i) {
        if (name[i] == '=') {
            return failure<usize>(Status::invalid);
        }
    }
    // The name as UTF-16, unchanged (no path conversion), and a terminator.
    u16 name_units[path_limit];
    WideWriter name_writer = {name_units, 0, path_limit};
    if (writer_put_utf8(name_writer, name) != Status::ok) {
        return failure<usize>(Status::invalid);
    }
    writer_put(name_writer, 0);
    // First into a local buffer; a longer value (at most 32767 units) goes
    // through a reservation of the size Windows reports.
    u16 local[512];
    u16* units = local;
    usize capacity = 512;
    u8* reserved = nullptr;
    usize reserved_bytes = 0;
    usize length = 0;
    Status status = Status::ok;
    while (true) {
        foreign::SetLastError(0);
        unsigned long reported = foreign::GetEnvironmentVariableW(name_units, units, static_cast<unsigned long>(capacity));
        if (reported == 0) {
            unsigned long error = foreign::GetLastError();
            if (error == os_facts::error_envvar_not_found) {
                status = Status::missing;
            } else if (error != 0) {
                status = status_from_error(error);
            }
            length = 0;
            break;
        }
        if (reported < capacity) {
            length = reported;
            break;
        }
        // Too small: `reported` is the size needed, terminator included.
        if (reserved != nullptr) {
            Status released = release(reserved, reserved_bytes);
            if (released != Status::ok) {
                trap(Fault::system, MIR_SITE);
            }
            reserved = nullptr;
        }
        Result<usize> bytes = align_up(static_cast<usize>(reported) * sizeof(u16), page_bytes());
        if (bytes.status != Status::ok) {
            status = Status::limit;
            break;
        }
        Result<u8*> region = reserve(bytes.value);
        if (region.status != Status::ok) {
            status = region.status;
            break;
        }
        if (commit(region.value, bytes.value) != Status::ok) {
            Status released = release(region.value, bytes.value);
            if (released != Status::ok) {
                trap(Fault::system, MIR_SITE);
            }
            status = Status::limit;
            break;
        }
        reserved = region.value;
        reserved_bytes = bytes.value;
        units = reinterpret_cast<u16*>(reserved);
        capacity = bytes.value / sizeof(u16);
    }
    Result<usize> narrowed = failure<usize>(status);
    if (status == Status::ok) {
        narrowed = narrow_into(units, length, storage);
    }
    if (reserved != nullptr) {
        Status released = release(reserved, reserved_bytes);
        if (released != Status::ok) {
            trap(Fault::system, MIR_SITE);
        }
    }
    return narrowed;
}

Result<usize> current_directory(MutableBytes storage) {
    u16 units[wide_path_units];
    unsigned long reported = foreign::GetCurrentDirectoryW(static_cast<unsigned long>(wide_path_units), units);
    if (reported == 0) {
        return failure<usize>(last_status());
    }
    // A directory longer than any MIR path is `unsupported`.
    if (reported >= wide_path_units) {
        return failure<usize>(Status::unsupported);
    }
    return narrow_into(units, reported, storage);
}

Result<usize> read_in(MutableBytes into) {
    void* handle = foreign::GetStdHandle(os_facts::std_input_handle);
    if (handle == nullptr || is_invalid_handle(handle)) {
        return failure<usize>(Status::invalid);
    }
    return pipe_read(file_of(handle), into);
}

Status write_out(Bytes bytes) {
    return write_standard(os_facts::std_output_handle, bytes);
}

Status write_err(Bytes bytes) {
    return write_standard(os_facts::std_error_handle, bytes);
}

void exit(i32 code) {
    foreign::ExitProcess(static_cast<unsigned int>(code));
}

} // namespace mir::core::os

// ---- Entry ---------------------------------------------------------------

namespace mir::core::os {
namespace {

// Splits the command line by the Microsoft C runtime's rules (as the UCRT
// parses it; shell32 is not linked). argv[0]: quotes toggle and are
// dropped, with no escapes, up to an unquoted space or tab. Every later
// argument: 2n backslashes before a quote give n and the quote toggles
// quoting, 2n + 1 give n and a literal quote, a doubled quote inside quotes
// is one literal quote, other backslashes are literal, and an unquoted
// space or tab ends the argument.
struct CommandLineCursor {
    const u16* line;
    usize index;
};

[[nodiscard]] bool is_separator(u16 unit) {
    return unit == ' ' || unit == '\t';
}

// The program name into units[0, ...); returns its length.
usize parse_program_name(CommandLineCursor& cursor, u16* units) {
    usize written = 0;
    bool quoted = false;
    while (cursor.line[cursor.index] != 0) {
        u16 unit = cursor.line[cursor.index];
        if (unit == '"') {
            quoted = !quoted;
            cursor.index = cursor.index + 1;
            continue;
        }
        if (!quoted && is_separator(unit)) {
            break;
        }
        units[written] = unit;
        written = written + 1;
        cursor.index = cursor.index + 1;
    }
    return written;
}

void put_backslashes(u16* units, usize& written, usize count) {
    for (usize i = 0; i < count; ++i) {
        units[written] = '\\';
        written = written + 1;
    }
}

// The next argument into units[0, ...); returns its length. The cursor
// stands at its first unit, past any separators.
usize parse_argument(CommandLineCursor& cursor, u16* units) {
    usize written = 0;
    bool quoted = false;
    while (true) {
        usize backslashes = 0;
        while (cursor.line[cursor.index] == '\\') {
            backslashes = backslashes + 1;
            cursor.index = cursor.index + 1;
        }
        u16 unit = cursor.line[cursor.index];
        if (unit == '"') {
            put_backslashes(units, written, backslashes / 2);
            if (backslashes % 2 == 1) {
                units[written] = '"';
                written = written + 1;
                cursor.index = cursor.index + 1;
                continue;
            }
            if (quoted && cursor.line[cursor.index + 1] == '"') {
                units[written] = '"';
                written = written + 1;
                cursor.index = cursor.index + 2;
                continue;
            }
            quoted = !quoted;
            cursor.index = cursor.index + 1;
            continue;
        }
        put_backslashes(units, written, backslashes);
        if (unit == 0 || (!quoted && is_separator(unit))) {
            return written;
        }
        units[written] = unit;
        written = written + 1;
        cursor.index = cursor.index + 1;
    }
}

void skip_separators(CommandLineCursor& cursor) {
    while (is_separator(cursor.line[cursor.index])) {
        cursor.index = cursor.index + 1;
    }
}

[[noreturn]] void refuse_command_line() {
    Status written = write_err(literal("mir: the command line holds an unpaired UTF-16 surrogate, which UTF-8 cannot carry\n"));
    (void)written;
    exit(2);
}

// Converts one parsed argument to UTF-8 at bytes[*used], records it in
// `table`, and advances `used`.
void record_argument(const u16* units, usize length, u8* bytes, usize& used, Bytes* table, usize slot) {
    Result<usize> measured = utf8_length(units, length);
    if (measured.status != Status::ok) {
        refuse_command_line();
    }
    utf8_write(units, length, bytes + used);
    Bytes argument = {bytes + used, measured.value};
    table[slot] = argument;
    used = used + measured.value;
}

} // namespace
} // namespace mir::core::os

// The process entry of Windows. Storage for the arguments is reserved and
// committed once, sized for the worst case of the command line's length L
// in units: at most L + 1 arguments (a table of Bytes), at most 3 UTF-8
// bytes per unit, and one scratch run of L units for the argument being
// parsed. It lives until the process ends.
extern "C" void mir_entry() {
    namespace core = ::mir::core;
    namespace os = ::mir::core::os;
    const core::u16* line = os::foreign::GetCommandLineW();
    core::usize line_units = 0;
    while (line[line_units] != 0) {
        line_units = line_units + 1;
    }
    core::usize slots = line_units + 1;
    core::usize table_bytes = slots * sizeof(core::Bytes);
    core::usize text_bytes = 3 * line_units;
    core::usize scratch_bytes = slots * sizeof(core::u16);
    core::usize total = table_bytes + text_bytes + scratch_bytes;
    core::Result<core::usize> reservation = core::align_up(total, os::page_bytes());
    if (reservation.status != core::Status::ok) {
        core::trap(core::Fault::memory, MIR_SITE);
    }
    core::Result<core::u8*> storage = os::reserve(reservation.value);
    if (storage.status != core::Status::ok) {
        core::trap(core::Fault::memory, MIR_SITE);
    }
    if (os::commit(storage.value, reservation.value) != core::Status::ok) {
        core::trap(core::Fault::memory, MIR_SITE);
    }
    core::Bytes* table = reinterpret_cast<core::Bytes*>(storage.value);
    core::u8* text = storage.value + table_bytes;
    core::u16* scratch = reinterpret_cast<core::u16*>(text + text_bytes + (text_bytes % 2));
    // scratch_bytes includes one spare unit, which absorbs the alignment
    // step above when text_bytes is odd.

    os::CommandLineCursor cursor = {line, 0};
    core::usize used = 0;
    core::usize count = 0;
    core::usize program_units = os::parse_program_name(cursor, scratch);
    os::record_argument(scratch, program_units, text, used, table, count);
    count = count + 1;
    while (true) {
        os::skip_separators(cursor);
        if (line[cursor.index] == 0) {
            break;
        }
        core::usize argument_units = os::parse_argument(cursor, scratch);
        os::record_argument(scratch, argument_units, text, used, table, count);
        count = count + 1;
    }
    core::Span<core::Bytes> arguments = {table, count};
    int code = mir_main(arguments);
    os::exit(code);
}
