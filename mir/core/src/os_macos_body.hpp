// MIR.Core module 2, `os`: what macOS does differently from Linux. Compiled
// on macOS only, beside os_posix.cpp.

#include "os_foreign_posix.hpp"

namespace mir::core::os {

static_assert(os_facts::size_stat_st_dev == sizeof(i32), "st_dev is dev_t, __int32_t");
static_assert(os_facts::size_stat_st_mode == sizeof(u16), "st_mode is mode_t, __uint16_t");
static_assert(os_facts::size_stat_st_ino == sizeof(u64), "st_ino is the 64-bit ino_t");
static_assert(os_facts::size_stat_st_size == sizeof(i64), "st_size is off_t");
static_assert(os_facts::size_dirent_d_namlen == sizeof(u16), "d_namlen is the 64-bit-inode __uint16_t");
static_assert(os_facts::offset_dirent_d_name + os_facts::size_dirent_d_name <= os_facts::size_dirent, "d_name lies in struct dirent");

namespace {

constexpr i64 nanoseconds_per_second = 1000000000;

// One struct timespec inside a struct stat as nanoseconds since the epoch;
// `unsupported` beyond what i64 nanoseconds represent.
[[nodiscard]] Result<i64> timespec_ns(const u8* record, usize timespec_offset) {
    i64 seconds = posix::load_field<i64>(record, timespec_offset + os_facts::offset_timespec_tv_sec);
    i64 nanoseconds = posix::load_field<i64>(record, timespec_offset + os_facts::offset_timespec_tv_nsec);
    Result<i64> scaled = mul(seconds, nanoseconds_per_second);
    if (scaled.status != Status::ok) {
        return failure<i64>(Status::unsupported);
    }
    Result<i64> total = add(scaled.value, nanoseconds);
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

void close_quietly(int descriptor) {
    int closed = foreign::close(descriptor);
    (void)closed; // the descriptor is gone whatever close reports
}

} // namespace

namespace posix {

int last_error() {
    return *foreign::__error();
}

Status sync_descriptor(int descriptor) {
    // fsync on macOS reaches the drive but not through its cache;
    // F_FULLFSYNC asks the drive to flush. File systems that cannot (some
    // network and FAT volumes) refuse it, and fsync is the most they offer.
    while (true) {
        if (foreign::fcntl(descriptor, os_facts::f_fullfsync) != -1) {
            return Status::ok;
        }
        int error = last_error();
        if (error == os_facts::eintr) {
            continue;
        }
        if (error == os_facts::ebadf) {
            return Status::invalid;
        }
        break;
    }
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
    // macOS has no pipe2. Between pipe and fcntl another thread's fork could
    // copy the ends without close-on-exec; every MIR spawn sets
    // POSIX_SPAWN_CLOEXEC_DEFAULT, so no MIR child inherits them.
    if (foreign::pipe(ends) != 0) {
        return status_from_error(last_error());
    }
    for (usize i = 0; i < 2; ++i) {
        if (foreign::fcntl(ends[i], os_facts::f_setfd, os_facts::fd_cloexec) == -1) {
            Status status = status_from_error(last_error());
            close_quietly(ends[0]);
            close_quietly(ends[1]);
            ends[0] = -1;
            ends[1] = -1;
            return status;
        }
    }
    return Status::ok;
}

} // namespace posix

Status decommit(u8* address, usize bytes) {
    usize page = page_bytes();
    require(reinterpret_cast<uptr>(address) % page == 0 && bytes % page == 0, MIR_SITE);
    // A fresh anonymous mapping laid over the range with MAP_FIXED, in one
    // call: the old pages and their backing go back to the system and the
    // range stays reserved with no access. MADV_FREE_REUSABLE would return
    // the backing too, but leaves the old contents readable until the system
    // reclaims them, and os.hpp promises zero pages after a later commit.
    int flags = os_facts::map_fixed | os_facts::map_private | os_facts::map_anonymous | os_facts::map_noreserve;
    void* replaced = foreign::mmap(address, bytes, os_facts::prot_none, flags, -1, 0);
    if (reinterpret_cast<uptr>(replaced) == os_facts::map_failed) {
        return posix::status_from_error(posix::last_error());
    }
    if (replaced != address) {
        trap(Fault::system, MIR_SITE);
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
    foreign::StatRecord record;
    while (true) {
        if (foreign::stat_link(text.text, &record) == 0) {
            break;
        }
        int error = posix::last_error();
        if (error != os_facts::eintr) {
            return failure<FileFacts>(posix::status_from_error(error), none);
        }
    }
    i32 device = posix::load_field<i32>(record.bytes, os_facts::offset_stat_st_dev);
    u16 mode = posix::load_field<u16>(record.bytes, os_facts::offset_stat_st_mode);
    u64 node = posix::load_field<u64>(record.bytes, os_facts::offset_stat_st_ino);
    i64 bytes = posix::load_field<i64>(record.bytes, os_facts::offset_stat_st_size);
    Result<i64> modified = timespec_ns(record.bytes, os_facts::offset_stat_st_mtimespec);
    Result<i64> changed = timespec_ns(record.bytes, os_facts::offset_stat_st_ctimespec);
    if (modified.status != Status::ok || changed.status != Status::ok || bytes < 0) {
        return failure<FileFacts>(Status::unsupported, none);
    }
    // dev_t is signed; its 32 bits are the identity, taken without sign.
    u64 volume = static_cast<u64>(static_cast<u32>(device));
    FileIdentity identity = {volume, node};
    FileFacts described = {kind_of_mode(mode), static_cast<u64>(bytes), identity, modified.value, changed.value};
    return success(described);
}

Result<ListingCounts> list_directory(Bytes path, ListingStorage storage) {
    ListingCounts none = {0, 0};
    posix::CPath text;
    Status converted = posix::c_path(path, text);
    if (converted != Status::ok) {
        return failure<ListingCounts>(converted, none);
    }
    foreign::DirectoryStream* stream = nullptr;
    while (stream == nullptr) {
        stream = foreign::directory_open(text.text);
        if (stream == nullptr) {
            int error = posix::last_error();
            if (error != os_facts::eintr) {
                return failure<ListingCounts>(posix::status_from_error(error), none);
            }
        }
    }
    posix::ListingFill fill = posix::listing_begin(storage);
    Status status = Status::ok;
    while (true) {
        // readdir reports the end and a failure both by a null entry; errno,
        // cleared first, tells them apart.
        *foreign::__error() = 0;
        const foreign::DirectoryRecord* entry = foreign::directory_read(stream);
        if (entry == nullptr) {
            int error = posix::last_error();
            if (error == os_facts::eintr) {
                continue;
            }
            if (error != 0) {
                status = posix::status_from_error(error);
            }
            break;
        }
        const u8* record = (*entry).bytes;
        usize length = posix::load_field<u16>(record, os_facts::offset_dirent_d_namlen);
        if (length > os_facts::size_dirent_d_name) {
            status = Status::corrupt;
            break;
        }
        Bytes name = {record + os_facts::offset_dirent_d_name, length};
        posix::listing_add(fill, name);
    }
    int closed = foreign::closedir(stream);
    (void)closed; // closing a read-only stream has nothing to flush
    if (status != Status::ok) {
        return failure<ListingCounts>(status, none);
    }
    return posix::listing_finish(fill);
}

u32 processor_count() {
    int count = 0;
    usize length = sizeof count;
    int result = foreign::sysctlbyname("hw.activecpu", &count, &length, nullptr, 0);
    if (result != 0 || length != sizeof count || count < 1) {
        return 1;
    }
    return static_cast<u32>(count);
}

u64 monotonic_ns() {
    // CLOCK_UPTIME_RAW: monotonic, not advancing while asleep, nanoseconds.
    unsigned long long now = foreign::clock_gettime_nsec_np(static_cast<foreign::ClockId>(os_facts::clock_uptime_raw));
    return static_cast<u64>(now);
}

} // namespace mir::core::os
