// MIR.Core module 2, `os`: what Linux does differently from macOS. Compiled
// on Linux only, beside os_posix.cpp. File facts and directory entries come
// from the kernel-stable statx and getdents64 records, through glibc's
// syscall, rather than from glibc's stat and readdir structures.

#include "os_foreign_posix.hpp"

namespace mir::core::os {

static_assert(os_facts::size_statx_stx_mask == sizeof(u32), "stx_mask is __u32");
static_assert(os_facts::size_statx_stx_mode == sizeof(u16), "stx_mode is __u16");
static_assert(os_facts::size_statx_stx_ino == sizeof(u64), "stx_ino is __u64");
static_assert(os_facts::size_statx_stx_size == sizeof(u64), "stx_size is __u64");
static_assert(os_facts::size_statx_stx_dev_major == sizeof(u32), "stx_dev_major is __u32");
static_assert(os_facts::size_statx_stx_dev_minor == sizeof(u32), "stx_dev_minor is __u32");
static_assert(os_facts::size_statx_timestamp_tv_sec == sizeof(i64), "statx_timestamp tv_sec is __s64");
static_assert(os_facts::size_statx_timestamp_tv_nsec == sizeof(u32), "statx_timestamp tv_nsec is __u32");
static_assert(os_facts::size_linux_dirent64_d_reclen == sizeof(u16), "d_reclen is unsigned short");
static_assert(os_facts::align_statx <= 16, "statx record alignment");

namespace {

// getdents64 fills this many bytes of the stack per call.
constexpr usize listing_buffer_bytes = 32768;

// sched_getaffinity's mask: 8192 processors.
constexpr usize affinity_mask_bytes = 1024;

constexpr i64 nanoseconds_per_second = 1000000000;

// The fields of statx that `facts` reads; the kernel reports in stx_mask
// which of them it filled.
constexpr u32 statx_fields_used = os_facts::statx_type | os_facts::statx_mode | os_facts::statx_ino | os_facts::statx_size | os_facts::statx_mtime | os_facts::statx_ctime;

// Seconds and nanoseconds of one statx_timestamp as nanoseconds since the
// epoch; `unsupported` when the time lies beyond what i64 nanoseconds
// represent (about 292 years from 1970).
[[nodiscard]] Result<i64> timestamp_ns(const u8* record, usize timestamp_offset) {
    i64 seconds = posix::load_field<i64>(record, timestamp_offset + os_facts::offset_statx_timestamp_tv_sec);
    u32 nanoseconds = posix::load_field<u32>(record, timestamp_offset + os_facts::offset_statx_timestamp_tv_nsec);
    Result<i64> scaled = mul(seconds, nanoseconds_per_second);
    if (scaled.status != Status::ok) {
        return failure<i64>(Status::unsupported);
    }
    Result<i64> total = add(scaled.value, static_cast<i64>(nanoseconds));
    if (total.status != Status::ok) {
        return failure<i64>(Status::unsupported);
    }
    return success(total.value);
}

[[nodiscard]] FileKind kind_of_mode(u32 mode) {
    u32 type = mode & os_facts::s_ifmt;
    if (type == os_facts::s_ifreg) {
        return FileKind::file;
    }
    if (type == os_facts::s_ifdir) {
        return FileKind::directory;
    }
    if (type == os_facts::s_iflnk) {
        return FileKind::link;
    }
    return FileKind::other;
}

[[nodiscard]] FileFacts empty_facts() {
    FileFacts none = {FileKind::other, 0, {0, 0}, 0, 0};
    return none;
}

} // namespace

namespace posix {

int last_error() {
    return *foreign::__errno_location();
}

Status sync_descriptor(int descriptor) {
    while (true) {
        if (foreign::fsync(descriptor) == 0) {
            return Status::ok;
        }
        int error = last_error();
        if (error != os_facts::eintr) {
            return status_from_error(error);
        }
    }
}

Status make_pipe(int (&ends)[2]) {
    if (foreign::pipe2(ends, os_facts::o_cloexec) != 0) {
        return status_from_error(last_error());
    }
    return Status::ok;
}

} // namespace posix

Status decommit(u8* address, usize bytes) {
    usize page = page_bytes();
    require(reinterpret_cast<uptr>(address) % page == 0 && bytes % page == 0, MIR_SITE);
    // MADV_DONTNEED on a private anonymous mapping drops the pages; the next
    // touch after a commit maps fresh zero pages.
    if (foreign::madvise(address, bytes, os_facts::madv_dontneed) != 0) {
        return posix::status_from_error(posix::last_error());
    }
    if (foreign::mprotect(address, bytes, os_facts::prot_none) != 0) {
        return posix::status_from_error(posix::last_error());
    }
    return Status::ok;
}

Result<FileFacts> facts(Bytes path) {
    FileFacts none = empty_facts();
    posix::CPath text;
    Status converted = posix::c_path(path, text);
    if (converted != Status::ok) {
        return failure<FileFacts>(converted, none);
    }
    alignas(16) u8 record[os_facts::size_statx];
    while (true) {
        long result = foreign::syscall(os_facts::sys_statx, static_cast<long>(os_facts::at_fdcwd), text.text, static_cast<long>(os_facts::at_symlink_nofollow), static_cast<long>(statx_fields_used), record);
        if (result == 0) {
            break;
        }
        int error = posix::last_error();
        if (error != os_facts::eintr) {
            return failure<FileFacts>(posix::status_from_error(error), none);
        }
    }
    u32 filled = posix::load_field<u32>(record, os_facts::offset_statx_stx_mask);
    if ((filled & statx_fields_used) != statx_fields_used) {
        return failure<FileFacts>(Status::unsupported, none);
    }
    u16 mode = posix::load_field<u16>(record, os_facts::offset_statx_stx_mode);
    u64 bytes = posix::load_field<u64>(record, os_facts::offset_statx_stx_size);
    u64 node = posix::load_field<u64>(record, os_facts::offset_statx_stx_ino);
    u32 device_major = posix::load_field<u32>(record, os_facts::offset_statx_stx_dev_major);
    u32 device_minor = posix::load_field<u32>(record, os_facts::offset_statx_stx_dev_minor);
    Result<i64> modified = timestamp_ns(record, os_facts::offset_statx_stx_mtime);
    Result<i64> changed = timestamp_ns(record, os_facts::offset_statx_stx_ctime);
    if (modified.status != Status::ok || changed.status != Status::ok) {
        return failure<FileFacts>(Status::unsupported, none);
    }
    u64 volume = (static_cast<u64>(device_major) << 32) | static_cast<u64>(device_minor);
    FileIdentity identity = {volume, node};
    FileFacts described = {kind_of_mode(mode), bytes, identity, modified.value, changed.value};
    return success(described);
}

Result<ListingCounts> list_directory(Bytes path, ListingStorage storage) {
    ListingCounts none = {0, 0};
    posix::CPath text;
    Status converted = posix::c_path(path, text);
    if (converted != Status::ok) {
        return failure<ListingCounts>(converted, none);
    }
    int flags = os_facts::o_rdonly | os_facts::o_directory | os_facts::o_cloexec;
    int descriptor = -1;
    while (descriptor < 0) {
        descriptor = foreign::open(text.text, flags);
        if (descriptor < 0) {
            int error = posix::last_error();
            if (error != os_facts::eintr) {
                return failure<ListingCounts>(posix::status_from_error(error), none);
            }
        }
    }

    posix::ListingFill fill = posix::listing_begin(storage);
    alignas(8) u8 buffer[listing_buffer_bytes];
    Status status = Status::ok;
    while (status == Status::ok) {
        long transferred = foreign::syscall(os_facts::sys_getdents64, static_cast<long>(descriptor), buffer, static_cast<long>(listing_buffer_bytes));
        if (transferred < 0) {
            int error = posix::last_error();
            if (error != os_facts::eintr) {
                status = posix::status_from_error(error);
            }
            continue;
        }
        if (transferred == 0) {
            break;
        }
        usize end = static_cast<usize>(transferred);
        usize offset = 0;
        while (offset < end) {
            // Each linux_dirent64 is d_reclen bytes; d_name is zero-terminated
            // within it. A record that does not fit what the kernel returned
            // contradicts the format.
            if (end - offset < os_facts::offset_linux_dirent64_d_name) {
                status = Status::corrupt;
                break;
            }
            usize record_bytes = posix::load_field<u16>(buffer + offset, os_facts::offset_linux_dirent64_d_reclen);
            if (record_bytes < os_facts::offset_linux_dirent64_d_name || record_bytes > end - offset) {
                status = Status::corrupt;
                break;
            }
            const u8* name = buffer + offset + os_facts::offset_linux_dirent64_d_name;
            usize capacity = record_bytes - os_facts::offset_linux_dirent64_d_name;
            usize length = 0;
            while (length < capacity && name[length] != 0) {
                length = length + 1;
            }
            Bytes entry = {name, length};
            posix::listing_add(fill, entry);
            offset = offset + record_bytes;
        }
    }
    int closed = foreign::close(descriptor);
    (void)closed; // a read-only directory descriptor has nothing to flush
    if (status != Status::ok) {
        return failure<ListingCounts>(status, none);
    }
    return posix::listing_finish(fill);
}

u32 processor_count() {
    alignas(8) u8 mask[affinity_mask_bytes];
    // The raw system call returns the number of mask bytes it wrote.
    long written = foreign::syscall(os_facts::sys_sched_getaffinity, 0L, static_cast<long>(affinity_mask_bytes), mask);
    if (written <= 0) {
        return 1;
    }
    usize bytes = minimum(static_cast<usize>(written), affinity_mask_bytes);
    u32 count = 0;
    for (usize i = 0; i < bytes; ++i) {
        count = count + population(mask[i]);
    }
    return maximum(count, static_cast<u32>(1));
}

u64 monotonic_ns() {
    foreign::Timespec time;
    if (foreign::clock_gettime(os_facts::clock_monotonic, &time) != 0) {
        trap(Fault::system, MIR_SITE);
    }
    i64 seconds = posix::load_field<i64>(time.bytes, os_facts::offset_timespec_tv_sec);
    i64 nanoseconds = posix::load_field<i64>(time.bytes, os_facts::offset_timespec_tv_nsec);
    u64 whole = static_cast<u64>(seconds) * static_cast<u64>(nanoseconds_per_second);
    return whole + static_cast<u64>(nanoseconds);
}

} // namespace mir::core::os
