// MIR.Core module 2, `os`: everything Linux and macOS share, compiled on
// both. os_linux.cpp and os_macos.cpp define what differs (decommit, sync,
// facts, listing, processor count, clock, errno, pipe creation). Every call
// that can fail with EINTR is retried inside this boundary; short transfers
// are continued until complete or failed. Every descriptor MIR opens is
// close-on-exec, so a child receives only the three streams it is given.

#include "os_foreign_posix.hpp"

namespace mir::core::os {

static_assert(sizeof(Parker) == 192 && alignof(Parker) == 16, "Parker is 192 bytes, 16-aligned (os.hpp)");
static_assert(sizeof(foreign::ThreadId) == os_facts::size_pthread_t, "pthread_t as observed");
static_assert(os_facts::size_pthread_t == sizeof(uptr), "pthread_t fits Thread::handle");
static_assert(os_facts::size_timespec_tv_sec == sizeof(i64), "timespec seconds are 64-bit");
static_assert(os_facts::size_timespec_tv_nsec == sizeof(i64), "timespec nanoseconds are a 64-bit long");
static_assert(os_facts::align_pthread_mutex_t <= 16 && os_facts::align_pthread_cond_t <= 16, "Parker storage is 16-aligned");
static_assert(sizeof(foreign::FileOffset) == sizeof(i64), "off_t is 64-bit");
static_assert(sizeof(foreign::SignedSize) == sizeof(isize), "ssize_t is pointer-sized");

namespace {

// The largest transfer asked of the system in one call; Linux moves at most
// 0x7ffff000 bytes per read or write.
constexpr usize io_chunk_bytes = usize{1} << 30;

// The largest file offset off_t represents.
constexpr u64 max_file_offset = 0x7fffffffffffffffULL;

constexpr usize minimum_stack_bytes = usize{64} << 10;

// The commit granularity, read once from sysconf. Racing first readers
// store the same value.
Atomic<usize> page_bytes_cache = {0};

[[nodiscard]] File file_of(int descriptor) {
    File file = {descriptor};
    return file;
}

[[nodiscard]] int descriptor_of(File file) {
    return static_cast<int>(file.handle);
}

// Writes all of `bytes` to `descriptor` with write(2), continuing short
// writes and retrying EINTR. On failure an unknown prefix was written.
[[nodiscard]] Status write_all(int descriptor, Bytes bytes) {
    usize written = 0;
    while (written < bytes.count) {
        usize request = minimum(bytes.count - written, io_chunk_bytes);
        foreign::SignedSize transferred = foreign::write(descriptor, bytes.data + written, request);
        if (transferred < 0) {
            int error = posix::last_error();
            if (error == os_facts::eintr) {
                continue;
            }
            return posix::status_from_error(error);
        }
        if (transferred == 0) {
            return Status::io;
        }
        written = written + static_cast<usize>(transferred);
    }
    return Status::ok;
}

[[nodiscard]] bool is_page_aligned(const u8* address, usize bytes) {
    usize page = page_bytes();
    uptr start = reinterpret_cast<uptr>(address);
    return start % page == 0 && bytes % page == 0;
}

// ---- Status translation --------------------------------------------------

struct ErrorStatus {
    int error;
    Status status;
};

// The one table of this system. Values come from the facts, so the same
// text serves glibc and libSystem; where two names share a value on one
// system (EAGAIN and EWOULDBLOCK, ENOTSUP and EOPNOTSUPP on Linux) the first
// entry decides, and both entries agree.
constexpr ErrorStatus error_statuses[] = {
    {os_facts::enoent, Status::missing},
    {os_facts::enotdir, Status::missing},
    {os_facts::esrch, Status::missing},
    {os_facts::echild, Status::missing},
    {os_facts::eexist, Status::exists},
    {os_facts::eacces, Status::denied},
    {os_facts::eperm, Status::denied},
    {os_facts::erofs, Status::denied},
    {os_facts::eagain, Status::busy},
    {os_facts::ewouldblock, Status::busy},
    {os_facts::ebusy, Status::busy},
    {os_facts::etxtbsy, Status::busy},
    {os_facts::enomem, Status::limit},
    {os_facts::enospc, Status::limit},
    {os_facts::enfile, Status::limit},
    {os_facts::emfile, Status::limit},
    {os_facts::enametoolong, Status::limit},
    {os_facts::edquot, Status::limit},
    {os_facts::efbig, Status::limit},
    {os_facts::emlink, Status::limit},
    {os_facts::eloop, Status::limit},
    {os_facts::eoverflow, Status::limit},
    {os_facts::einval, Status::invalid},
    {os_facts::ebadf, Status::invalid},
    {os_facts::eisdir, Status::invalid},
    {os_facts::enotempty, Status::invalid},
    {os_facts::espipe, Status::invalid},
    {os_facts::enotsup, Status::unsupported},
    {os_facts::eopnotsupp, Status::unsupported},
    {os_facts::exdev, Status::unsupported},
    {os_facts::enosys, Status::unsupported},
};

// ---- Threads -------------------------------------------------------------

// The start of one thread, in a page reserved for it by thread_start and
// released by the thread itself once it has copied the fields.
struct ThreadStart {
    ThreadEntry entry;
    void* context;
    usize record_bytes;
};

void* thread_trampoline(void* argument) {
    ThreadStart* start = static_cast<ThreadStart*>(argument);
    ThreadEntry entry = (*start).entry;
    void* context = (*start).context;
    usize record_bytes = (*start).record_bytes;
    Status released = release(static_cast<u8*>(argument), record_bytes);
    if (released != Status::ok) {
        trap(Fault::system, MIR_SITE);
    }
    entry(context);
    return nullptr;
}

// ---- Parker layout -------------------------------------------------------

[[nodiscard]] constexpr usize align_sixteen(usize bytes) {
    return (bytes + 15) & ~static_cast<usize>(15);
}

// Parker::storage holds, in order, the mutex, the condition variable and the
// 32-bit token, each at a 16-byte boundary.
constexpr usize parker_mutex_offset = 0;
constexpr usize parker_condition_offset = align_sixteen(os_facts::size_pthread_mutex_t);
constexpr usize parker_token_offset = parker_condition_offset + align_sixteen(os_facts::size_pthread_cond_t);

static_assert(parker_token_offset + sizeof(u32) <= sizeof(Parker), "a Parker holds a mutex, a condition variable and a 32-bit token");

[[nodiscard]] foreign::PthreadMutex* parker_mutex(Parker& parker) {
    return reinterpret_cast<foreign::PthreadMutex*>(parker.storage + parker_mutex_offset);
}

[[nodiscard]] foreign::PthreadCond* parker_condition(Parker& parker) {
    return reinterpret_cast<foreign::PthreadCond*>(parker.storage + parker_condition_offset);
}

// The token is read and written only with the mutex held.
[[nodiscard]] u32 parker_token(const Parker& parker) {
    u32 token = 0;
    __builtin_memcpy(&token, parker.storage + parker_token_offset, sizeof token);
    return token;
}

void parker_set_token(Parker& parker, u32 token) {
    __builtin_memcpy(parker.storage + parker_token_offset, &token, sizeof token);
}

// Holds a Parker's mutex for the life of the scope. A mutex that cannot be
// taken or given back is a broken invariant of the system, not a status.
struct HeldMutex {
    foreign::PthreadMutex* mutex;

    explicit HeldMutex(foreign::PthreadMutex* held) : mutex(held) {
        if (foreign::pthread_mutex_lock(mutex) != 0) {
            trap(Fault::system, MIR_SITE);
        }
    }

    ~HeldMutex() {
        if (foreign::pthread_mutex_unlock(mutex) != 0) {
            trap(Fault::system, MIR_SITE);
        }
    }

    HeldMutex(const HeldMutex&) = delete;
    HeldMutex& operator=(const HeldMutex&) = delete;
};

// ---- Processes -----------------------------------------------------------

// The C strings and pointer arrays posix_spawn reads, in one reservation
// owned by spawn and released before it returns: the argv and envp arrays
// first (pointer-aligned at the reservation's start), then the strings.
struct SpawnStrings {
    u8* base;
    usize bytes;
    char* program;
    char* directory; // null when the parent's directory is kept
    char** arguments;
    char** environment;
};

[[nodiscard]] SpawnStrings spawn_strings_empty() {
    SpawnStrings strings = {nullptr, 0, nullptr, nullptr, nullptr, nullptr};
    return strings;
}

[[nodiscard]] Status add_to(usize& total, usize amount) {
    Result<usize> sum = add(total, amount);
    if (sum.status != Status::ok) {
        return Status::limit;
    }
    total = sum.value;
    return Status::ok;
}

[[nodiscard]] bool holds_zero_byte(Bytes text) {
    for (usize i = 0; i < text.count; ++i) {
        if (text[i] == 0) {
            return true;
        }
    }
    return false;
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

// Copies `text` and a terminator at `cursor`, advances it, and returns the
// string's start.
char* place_string(char*& cursor, Bytes text) {
    char* start = cursor;
    if (text.count != 0) {
        __builtin_memcpy(start, text.data, text.count);
    }
    start[text.count] = 0;
    cursor = start + text.count + 1;
    return start;
}

// Validates `command` and builds its strings. On failure nothing is
// reserved and `strings` is unchanged.
[[nodiscard]] Status spawn_strings_build(const Command& command, SpawnStrings& strings) {
    if (command.program.count == 0) {
        return Status::invalid;
    }
    if (command.program.count >= path_limit || command.working_directory.count >= path_limit) {
        return Status::limit;
    }
    if (holds_zero_byte(command.program) || holds_zero_byte(command.working_directory)) {
        return Status::invalid;
    }
    usize text_bytes = 0;
    Status status = add_to(text_bytes, command.program.count + 1);
    if (status == Status::ok && command.working_directory.count != 0) {
        status = add_to(text_bytes, command.working_directory.count + 1);
    }
    for (usize i = 0; status == Status::ok && i < command.arguments.count; ++i) {
        Bytes argument = command.arguments[i];
        if (holds_zero_byte(argument)) {
            return Status::invalid;
        }
        status = add_to(text_bytes, argument.count);
        if (status == Status::ok) {
            status = add_to(text_bytes, 1);
        }
    }
    for (usize i = 0; status == Status::ok && i < command.environment.count; ++i) {
        Bytes entry = command.environment[i];
        if (holds_zero_byte(entry) || !is_environment_entry(entry)) {
            return Status::invalid;
        }
        status = add_to(text_bytes, entry.count);
        if (status == Status::ok) {
            status = add_to(text_bytes, 1);
        }
    }
    // argv: program, arguments, null. envp: entries, null.
    usize pointer_count = 0;
    if (status == Status::ok) {
        status = add_to(pointer_count, command.arguments.count);
    }
    if (status == Status::ok) {
        status = add_to(pointer_count, command.environment.count);
    }
    if (status == Status::ok) {
        status = add_to(pointer_count, 3);
    }
    if (status != Status::ok) {
        return status;
    }
    Result<usize> pointer_bytes = mul(pointer_count, sizeof(char*));
    if (pointer_bytes.status != Status::ok) {
        return Status::limit;
    }
    usize total = pointer_bytes.value;
    status = add_to(total, text_bytes);
    if (status != Status::ok) {
        return status;
    }
    Result<usize> reservation = align_up(total, page_bytes());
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

    char** arguments = reinterpret_cast<char**>(base.value);
    char** environment = arguments + (command.arguments.count + 2);
    char* cursor = reinterpret_cast<char*>(base.value + pointer_bytes.value);
    char* program = place_string(cursor, command.program);
    arguments[0] = program;
    for (usize i = 0; i < command.arguments.count; ++i) {
        arguments[i + 1] = place_string(cursor, command.arguments[i]);
    }
    arguments[command.arguments.count + 1] = nullptr;
    for (usize i = 0; i < command.environment.count; ++i) {
        environment[i] = place_string(cursor, command.environment[i]);
    }
    environment[command.environment.count] = nullptr;
    char* directory = nullptr;
    if (command.working_directory.count != 0) {
        directory = place_string(cursor, command.working_directory);
    }

    strings.base = base.value;
    strings.bytes = reservation.value;
    strings.program = program;
    strings.directory = directory;
    strings.arguments = arguments;
    strings.environment = environment;
    return Status::ok;
}

void spawn_strings_release(SpawnStrings& strings) {
    if (strings.base == nullptr) {
        return;
    }
    Status released = release(strings.base, strings.bytes);
    if (released != Status::ok) {
        trap(Fault::system, MIR_SITE);
    }
    strings = spawn_strings_empty();
}

// The descriptors of the three child streams while a spawn is prepared,
// indexed by the child's descriptor (0 input, 1 output, 2 error).
struct ChildStreams {
    int sources[3];      // dup2'ed onto the index in the child; -1 inherits
    int parent_ends[3];  // pipe ends returned in Process; -1 when none
    int child_ends[3];   // pipe ends the parent closes after the spawn; -1 when none
    int null_device;     // /dev/null, opened once for any StreamKind::null; -1 when none
};

[[nodiscard]] ChildStreams child_streams_empty() {
    ChildStreams streams = {{-1, -1, -1}, {-1, -1, -1}, {-1, -1, -1}, -1};
    return streams;
}

void close_descriptor(int& descriptor) {
    if (descriptor < 0) {
        return;
    }
    int result = foreign::close(descriptor);
    (void)result; // a close failure leaves nothing to recover: the descriptor is gone
    descriptor = -1;
}

[[nodiscard]] Status open_null_device(int& descriptor) {
    if (descriptor >= 0) {
        return Status::ok;
    }
    int flags = os_facts::o_rdwr | os_facts::o_cloexec;
    while (true) {
        int opened = foreign::open("/dev/null", flags);
        if (opened >= 0) {
            descriptor = opened;
            return Status::ok;
        }
        int error = posix::last_error();
        if (error != os_facts::eintr) {
            return posix::status_from_error(error);
        }
    }
}

// Prepares child stream `index` from `spec`. On failure the descriptors
// already recorded in `streams` stay recorded, for the caller to close.
[[nodiscard]] Status child_stream_prepare(ChildStreams& streams, usize index, StreamSpec spec) {
    switch (spec.kind) {
    case StreamKind::inherit:
        streams.sources[index] = -1;
        return Status::ok;
    case StreamKind::null: {
        Status opened = open_null_device(streams.null_device);
        if (opened != Status::ok) {
            return opened;
        }
        streams.sources[index] = streams.null_device;
        return Status::ok;
    }
    case StreamKind::pipe: {
        int ends[2] = {-1, -1};
        Status made = posix::make_pipe(ends);
        if (made != Status::ok) {
            return made;
        }
        int child_end = ends[1];
        int parent_end = ends[0];
        if (index == 0) {
            child_end = ends[0];
            parent_end = ends[1];
        }
        streams.sources[index] = child_end;
        streams.child_ends[index] = child_end;
        streams.parent_ends[index] = parent_end;
        return Status::ok;
    }
    case StreamKind::file:
        if (spec.file.handle == file_closed) {
            return Status::invalid;
        }
        streams.sources[index] = descriptor_of(spec.file);
        return Status::ok;
    case StreamKind::merge_with_output:
        if (index != 2) {
            return Status::invalid;
        }
        // The child's descriptor 1, already the output stream when the
        // actions run (they run in order, output before error).
        streams.sources[index] = 1;
        return Status::ok;
    default:
        break;
    }
    return Status::invalid;
}

void child_streams_close_child_side(ChildStreams& streams) {
    for (usize i = 0; i < 3; ++i) {
        close_descriptor(streams.child_ends[i]);
    }
    close_descriptor(streams.null_device);
}

void child_streams_close_parent_side(ChildStreams& streams) {
    for (usize i = 0; i < 3; ++i) {
        close_descriptor(streams.parent_ends[i]);
    }
}

[[nodiscard]] File file_or_closed(int descriptor) {
    if (descriptor < 0) {
        return closed_file();
    }
    return file_of(descriptor);
}

// Builds the file actions and attributes, starts the child and destroys
// both again. `process` is written only on success.
[[nodiscard]] Status spawn_child(const SpawnStrings& strings, const ChildStreams& streams, foreign::ProcessId& process) {
    foreign::SpawnFileActions actions;
    int result = foreign::posix_spawn_file_actions_init(&actions);
    if (result != 0) {
        return posix::status_from_error(result);
    }
    for (int target = 0; result == 0 && target < 3; ++target) {
        int source = streams.sources[target];
        if (source >= 0) {
            result = foreign::posix_spawn_file_actions_adddup2(&actions, source, target);
        } else {
#if defined(__APPLE__)
            // POSIX_SPAWN_CLOEXEC_DEFAULT closes every descriptor not named
            // by an action, the inherited standard streams included.
            result = foreign::posix_spawn_file_actions_addinherit_np(&actions, target);
#endif
        }
    }
    if (result == 0 && strings.directory != nullptr) {
        result = foreign::posix_spawn_file_actions_addchdir_np(&actions, strings.directory);
    }
    if (result != 0) {
        (void)foreign::posix_spawn_file_actions_destroy(&actions);
        return posix::status_from_error(result);
    }

    foreign::SpawnAttributes attributes;
    result = foreign::posix_spawnattr_init(&attributes);
    if (result != 0) {
        (void)foreign::posix_spawn_file_actions_destroy(&actions);
        return posix::status_from_error(result);
    }
    // The parent ignores SIGPIPE (see main); the child starts with every
    // signal at its default, SIGPIPE included.
    int flags = os_facts::posix_spawn_setsigdef;
#if defined(__APPLE__)
    flags = flags | os_facts::posix_spawn_cloexec_default;
#endif
    result = foreign::posix_spawnattr_setflags(&attributes, static_cast<short>(flags));
    foreign::SignalSet defaults;
    if (result == 0) {
        result = foreign::sigemptyset(&defaults) == 0 ? 0 : posix::last_error();
    }
    if (result == 0) {
        result = foreign::sigaddset(&defaults, os_facts::sigpipe) == 0 ? 0 : posix::last_error();
    }
    if (result == 0) {
        result = foreign::posix_spawnattr_setsigdefault(&attributes, &defaults);
    }
    foreign::ProcessId started = 0;
    if (result == 0) {
        result = foreign::posix_spawn(&started, strings.program, &actions, &attributes, strings.arguments, strings.environment);
    }
    (void)foreign::posix_spawnattr_destroy(&attributes);
    (void)foreign::posix_spawn_file_actions_destroy(&actions);
    if (result != 0) {
        return posix::status_from_error(result);
    }
    process = started;
    return Status::ok;
}

[[nodiscard]] Process empty_process() {
    Process process = {0, 0, closed_file(), closed_file(), closed_file()};
    return process;
}

} // namespace

// ---- Internal helpers shared with os_linux.cpp and os_macos.cpp ----------

namespace posix {

Status status_from_error(int error) {
    for (const ErrorStatus& entry : error_statuses) {
        if (entry.error == error) {
            return entry.status;
        }
    }
    return Status::io;
}

Status c_path(Bytes path, CPath& out) {
    if (path.count >= path_limit) {
        return Status::limit;
    }
    if (holds_zero_byte(path)) {
        return Status::invalid;
    }
    if (path.count != 0) {
        __builtin_memcpy(out.text, path.data, path.count);
    }
    out.text[path.count] = 0;
    return Status::ok;
}

ListingFill listing_begin(ListingStorage storage) {
    ListingFill fill = {storage, {0, 0}, false};
    return fill;
}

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
    // Counts of names in one directory cannot approach usize; a wrap would
    // be a broken invariant of the system.
    Result<usize> bytes = add(used_bytes, name.count);
    require(bytes.status == Status::ok, MIR_SITE);
    fill.required.names = used_names + 1;
    fill.required.name_bytes = bytes.value;
}

} // namespace posix

namespace {

// One sift of a max-heap of names ordered by `compare`: the element at
// `root` moves down within [0, end) until both children are not greater.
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

// In-place heap sort in ascending byte order: no recursion, no allocation,
// O(n log n) comparisons. Names in one directory are distinct, so the
// instability of heap sort is not observable.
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

} // namespace

namespace posix {

Result<ListingCounts> listing_finish(ListingFill& fill) {
    if (fill.overflowed) {
        return failure<ListingCounts>(Status::limit, fill.required);
    }
    Span<Bytes> filled = {fill.storage.names.data, fill.required.names};
    sort_names(filled);
    return success(fill.required);
}

} // namespace posix

// ---- Address space -------------------------------------------------------

usize page_bytes() {
    usize cached = page_bytes_cache.load(MemoryOrder::relaxed);
    if (cached != 0) {
        return cached;
    }
    long reported = foreign::sysconf(os_facts::sc_pagesize);
    if (reported <= 0 || !is_power_of_two(static_cast<u64>(reported))) {
        trap(Fault::system, MIR_SITE);
    }
    usize bytes = static_cast<usize>(reported);
    page_bytes_cache.store(bytes, MemoryOrder::relaxed);
    return bytes;
}

Result<u8*> reserve(usize bytes) {
    require(bytes != 0 && bytes % page_bytes() == 0, MIR_SITE);
    int flags = os_facts::map_private | os_facts::map_anonymous | os_facts::map_noreserve;
    void* address = foreign::mmap(nullptr, bytes, os_facts::prot_none, flags, -1, 0);
    if (reinterpret_cast<uptr>(address) == os_facts::map_failed) {
        return failure<u8*>(Status::limit);
    }
    return success(static_cast<u8*>(address));
}

Status commit(u8* address, usize bytes) {
    require(is_page_aligned(address, bytes), MIR_SITE);
    int protection = os_facts::prot_read | os_facts::prot_write;
    if (foreign::mprotect(address, bytes, protection) != 0) {
        int error = posix::last_error();
        if (error == os_facts::enomem || error == os_facts::eagain) {
            return Status::limit;
        }
        return posix::status_from_error(error);
    }
    return Status::ok;
}

Status release(u8* address, usize bytes) {
    require(is_page_aligned(address, bytes), MIR_SITE);
    if (foreign::munmap(address, bytes) != 0) {
        return posix::status_from_error(posix::last_error());
    }
    return Status::ok;
}

// ---- Files ---------------------------------------------------------------

Result<File> open(Bytes path, OpenMode mode) {
    posix::CPath text;
    Status converted = posix::c_path(path, text);
    if (converted != Status::ok) {
        return failure<File>(converted, closed_file());
    }
    int flags = 0;
    switch (mode) {
    case OpenMode::read:
        flags = os_facts::o_rdonly;
        break;
    case OpenMode::create_new:
        flags = os_facts::o_rdwr | os_facts::o_creat | os_facts::o_excl;
        break;
    case OpenMode::append:
        flags = os_facts::o_rdwr | os_facts::o_creat | os_facts::o_append;
        break;
    case OpenMode::read_write:
        flags = os_facts::o_rdwr | os_facts::o_creat;
        break;
    default:
        return failure<File>(Status::invalid, closed_file());
    }
    flags = flags | os_facts::o_cloexec;
    foreign::FileMode permissions = 0666;
    while (true) {
        int descriptor = foreign::open(text.text, flags, permissions);
        if (descriptor >= 0) {
            return success(file_of(descriptor));
        }
        int error = posix::last_error();
        if (error != os_facts::eintr) {
            return failure<File>(posix::status_from_error(error), closed_file());
        }
    }
}

Status close(File& file) {
    if (file.handle == file_closed) {
        return Status::invalid;
    }
    int descriptor = descriptor_of(file);
    file = closed_file();
    if (foreign::close(descriptor) == 0) {
        return Status::ok;
    }
    int error = posix::last_error();
    // An interrupted close has still released the descriptor (Linux, and the
    // cancellable libSystem close); retrying could close a reused number.
    if (error == os_facts::eintr) {
        return Status::ok;
    }
    return posix::status_from_error(error);
}

Result<usize> read_at(File file, u64 offset, MutableBytes into) {
    if (file.handle == file_closed) {
        return failure<usize>(Status::invalid);
    }
    Result<u64> end = add(offset, static_cast<u64>(into.count));
    if (end.status != Status::ok || end.value > max_file_offset) {
        return failure<usize>(Status::invalid);
    }
    int descriptor = descriptor_of(file);
    usize total = 0;
    while (total < into.count) {
        usize request = minimum(into.count - total, io_chunk_bytes);
        foreign::FileOffset position = static_cast<foreign::FileOffset>(offset + total);
        foreign::SignedSize transferred = foreign::pread(descriptor, into.data + total, request, position);
        if (transferred < 0) {
            int error = posix::last_error();
            if (error == os_facts::eintr) {
                continue;
            }
            return failure<usize>(posix::status_from_error(error));
        }
        if (transferred == 0) {
            break;
        }
        total = total + static_cast<usize>(transferred);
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
    int descriptor = descriptor_of(file);
    usize written = 0;
    while (written < bytes.count) {
        usize request = minimum(bytes.count - written, io_chunk_bytes);
        foreign::FileOffset position = static_cast<foreign::FileOffset>(offset + written);
        foreign::SignedSize transferred = foreign::pwrite(descriptor, bytes.data + written, request, position);
        if (transferred < 0) {
            int error = posix::last_error();
            if (error == os_facts::eintr) {
                continue;
            }
            return posix::status_from_error(error);
        }
        if (transferred == 0) {
            return Status::io;
        }
        written = written + static_cast<usize>(transferred);
    }
    return Status::ok;
}

Status append(File file, Bytes bytes) {
    if (file.handle == file_closed) {
        return Status::invalid;
    }
    return write_all(descriptor_of(file), bytes);
}

Result<u64> size(File file) {
    if (file.handle == file_closed) {
        return failure<u64>(Status::invalid);
    }
    // Every positioned transfer names its offset and appends go to the end,
    // so moving the descriptor's position here changes no other operation.
    foreign::FileOffset end = foreign::lseek(descriptor_of(file), 0, os_facts::seek_end);
    if (end < 0) {
        return failure<u64>(posix::status_from_error(posix::last_error()));
    }
    return success(static_cast<u64>(end));
}

Status sync(File file) {
    if (file.handle == file_closed) {
        return Status::invalid;
    }
    return posix::sync_descriptor(descriptor_of(file));
}

Status sync_directory(Bytes path) {
    posix::CPath text;
    Status converted = posix::c_path(path, text);
    if (converted != Status::ok) {
        return converted;
    }
    int flags = os_facts::o_rdonly | os_facts::o_directory | os_facts::o_cloexec;
    int descriptor = -1;
    while (descriptor < 0) {
        descriptor = foreign::open(text.text, flags);
        if (descriptor < 0) {
            int error = posix::last_error();
            if (error != os_facts::eintr) {
                return posix::status_from_error(error);
            }
        }
    }
    Status synced = posix::sync_descriptor(descriptor);
    close_descriptor(descriptor);
    return synced;
}

Status rename_replace(Bytes from, Bytes to) {
    posix::CPath from_text;
    posix::CPath to_text;
    Status converted = posix::c_path(from, from_text);
    if (converted == Status::ok) {
        converted = posix::c_path(to, to_text);
    }
    if (converted != Status::ok) {
        return converted;
    }
    if (foreign::rename(from_text.text, to_text.text) != 0) {
        return posix::status_from_error(posix::last_error());
    }
    return Status::ok;
}

Status remove(Bytes path) {
    posix::CPath text;
    Status converted = posix::c_path(path, text);
    if (converted != Status::ok) {
        return converted;
    }
    // remove(3): unlink, or rmdir for a directory.
    if (foreign::remove(text.text) != 0) {
        return posix::status_from_error(posix::last_error());
    }
    return Status::ok;
}

Status make_directory(Bytes path) {
    posix::CPath text;
    Status converted = posix::c_path(path, text);
    if (converted != Status::ok) {
        return converted;
    }
    foreign::FileMode permissions = 0777;
    if (foreign::mkdir(text.text, permissions) != 0) {
        return posix::status_from_error(posix::last_error());
    }
    return Status::ok;
}

[[nodiscard]] static Mapping empty_mapping() {
    Mapping mapping = {{nullptr, 0}, 0, 0, 0};
    return mapping;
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
    usize page = page_bytes();
    u64 aligned_offset = offset - offset % page;
    usize lead = static_cast<usize>(offset - aligned_offset);
    Result<usize> span = add(lead, length);
    if (span.status != Status::ok) {
        return failure<Mapping>(Status::limit, empty);
    }
    foreign::FileOffset position = static_cast<foreign::FileOffset>(aligned_offset);
    void* base = foreign::mmap(nullptr, span.value, os_facts::prot_read, os_facts::map_private, descriptor_of(file), position);
    if (reinterpret_cast<uptr>(base) == os_facts::map_failed) {
        return failure<Mapping>(posix::status_from_error(posix::last_error()), empty);
    }
    const u8* first = static_cast<const u8*>(base) + lead;
    Mapping mapping = {{first, length}, reinterpret_cast<uptr>(base), span.value, 0};
    return success(mapping);
}

Status unmap(Mapping& mapping) {
    if (mapping.span == 0) {
        mapping = empty_mapping();
        return Status::ok;
    }
    void* base = reinterpret_cast<void*>(mapping.base);
    usize span = mapping.span;
    mapping = empty_mapping();
    if (foreign::munmap(base, span) != 0) {
        return posix::status_from_error(posix::last_error());
    }
    return Status::ok;
}

Status lock(File file, LockKind kind, LockWait wait) {
    if (file.handle == file_closed) {
        return Status::invalid;
    }
    int operation = os_facts::lock_sh;
    if (kind == LockKind::exclusive) {
        operation = os_facts::lock_ex;
    }
    if (wait == LockWait::try_only) {
        operation = operation | os_facts::lock_nb;
    }
    while (true) {
        if (foreign::flock(descriptor_of(file), operation) == 0) {
            return Status::ok;
        }
        int error = posix::last_error();
        if (error != os_facts::eintr) {
            return posix::status_from_error(error);
        }
    }
}

Status unlock(File file) {
    if (file.handle == file_closed) {
        return Status::invalid;
    }
    if (foreign::flock(descriptor_of(file), os_facts::lock_un) != 0) {
        return posix::status_from_error(posix::last_error());
    }
    return Status::ok;
}

// ---- Threads -------------------------------------------------------------

Result<Thread> thread_start(ThreadEntry entry, void* context, usize stack_bytes) {
    Thread none = {0};
    usize page = page_bytes();
    usize requested = maximum(stack_bytes, minimum_stack_bytes);
    requested = maximum(requested, static_cast<usize>(os_facts::pthread_stack_min));
    Result<usize> stack = align_up(requested, page);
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

    foreign::PthreadAttr attributes;
    int result = foreign::pthread_attr_init(&attributes);
    foreign::ThreadId id = {};
    if (result == 0) {
        result = foreign::pthread_attr_setstacksize(&attributes, stack.value);
        if (result == 0) {
            result = foreign::pthread_create(&id, &attributes, thread_trampoline, start);
        }
        (void)foreign::pthread_attr_destroy(&attributes);
    }
    if (result != 0) {
        Status released = release(record.value, page);
        if (released != Status::ok) {
            trap(Fault::system, MIR_SITE);
        }
        return failure<Thread>(Status::limit, none);
    }
    Thread thread = {0};
    __builtin_memcpy(&thread.handle, &id, sizeof id);
    return success(thread);
}

Status thread_join(Thread& thread) {
    if (thread.handle == 0) {
        return Status::invalid;
    }
    foreign::ThreadId id = {};
    __builtin_memcpy(&id, &thread.handle, sizeof id);
    int result = foreign::pthread_join(id, nullptr);
    if (result != 0) {
        return posix::status_from_error(result);
    }
    thread.handle = 0;
    return Status::ok;
}

// ---- Parker --------------------------------------------------------------

Status parker_init(Parker& parker) {
    int result = foreign::pthread_mutex_init(parker_mutex(parker), nullptr);
    if (result != 0) {
        return posix::status_from_error(result);
    }
    result = foreign::pthread_cond_init(parker_condition(parker), nullptr);
    if (result != 0) {
        (void)foreign::pthread_mutex_destroy(parker_mutex(parker));
        return posix::status_from_error(result);
    }
    parker_set_token(parker, 0);
    return Status::ok;
}

void parker_destroy(Parker& parker) {
    if (foreign::pthread_cond_destroy(parker_condition(parker)) != 0) {
        trap(Fault::system, MIR_SITE);
    }
    if (foreign::pthread_mutex_destroy(parker_mutex(parker)) != 0) {
        trap(Fault::system, MIR_SITE);
    }
}

void park(Parker& parker) {
    HeldMutex held(parker_mutex(parker));
    while (parker_token(parker) == 0) {
        if (foreign::pthread_cond_wait(parker_condition(parker), held.mutex) != 0) {
            trap(Fault::system, MIR_SITE);
        }
    }
    parker_set_token(parker, 0);
}

void unpark(Parker& parker) {
    HeldMutex held(parker_mutex(parker));
    parker_set_token(parker, 1);
    if (foreign::pthread_cond_signal(parker_condition(parker)) != 0) {
        trap(Fault::system, MIR_SITE);
    }
}

// ---- Processes -----------------------------------------------------------

Result<Process> spawn(const Command& command) {
    Process failed = empty_process();
    SpawnStrings strings = spawn_strings_empty();
    Status status = spawn_strings_build(command, strings);
    if (status != Status::ok) {
        return failure<Process>(status, failed);
    }
    ChildStreams streams = child_streams_empty();
    status = child_stream_prepare(streams, 0, command.input);
    if (status == Status::ok) {
        status = child_stream_prepare(streams, 1, command.output);
    }
    if (status == Status::ok) {
        status = child_stream_prepare(streams, 2, command.error);
    }
    foreign::ProcessId started = 0;
    if (status == Status::ok) {
        status = spawn_child(strings, streams, started);
    }
    child_streams_close_child_side(streams);
    spawn_strings_release(strings);
    if (status != Status::ok) {
        child_streams_close_parent_side(streams);
        return failure<Process>(status, failed);
    }
    Process process = {static_cast<uptr>(started), static_cast<i64>(started), file_or_closed(streams.parent_ends[0]), file_or_closed(streams.parent_ends[1]), file_or_closed(streams.parent_ends[2])};
    return success(process);
}

Result<Exit> wait(Process& process) {
    Exit none = {ExitKind::code, 0};
    if (process.handle == 0) {
        return failure<Exit>(Status::invalid, none);
    }
    foreign::ProcessId child = static_cast<foreign::ProcessId>(process.id);
    Exit ended = none;
    while (true) {
        int status_word = 0;
        foreign::ProcessId waited = foreign::waitpid(child, &status_word, 0);
        if (waited < 0) {
            int error = posix::last_error();
            if (error == os_facts::eintr) {
                continue;
            }
            return failure<Exit>(posix::status_from_error(error), none);
        }
        if (waited != child) {
            trap(Fault::system, MIR_SITE);
        }
        int low = status_word & os_facts::wait_signal_mask;
        if (low == 0) {
            i32 code = (status_word >> os_facts::wait_exit_shift) & os_facts::wait_exit_mask;
            ended = {ExitKind::code, code};
            break;
        }
        if (low != os_facts::wait_signal_mask) {
            ended = {ExitKind::signal, low};
            break;
        }
        // A stop is reported only to a waitpid asking WUNTRACED, which this
        // one does not; keep waiting if it is ever seen.
    }
    process.handle = 0;
    return success(ended);
}

Status kill(const Process& process) {
    if (process.handle == 0) {
        return Status::invalid;
    }
    foreign::ProcessId child = static_cast<foreign::ProcessId>(process.id);
    if (foreign::kill(child, os_facts::sigkill) != 0) {
        return posix::status_from_error(posix::last_error());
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
    usize request = minimum(into.count, io_chunk_bytes);
    while (true) {
        foreign::SignedSize transferred = foreign::read(descriptor_of(pipe), into.data, request);
        if (transferred >= 0) {
            return success(static_cast<usize>(transferred));
        }
        int error = posix::last_error();
        if (error != os_facts::eintr) {
            return failure<usize>(posix::status_from_error(error));
        }
    }
}

Status pipe_write(File pipe, Bytes bytes) {
    if (pipe.handle == file_closed) {
        return Status::invalid;
    }
    return write_all(descriptor_of(pipe), bytes);
}

// ---- Process state -------------------------------------------------------

Result<usize> environment(Bytes name, MutableBytes storage) {
    // A name is non-empty and holds neither '=' nor a zero byte; anything
    // else names no variable and is refused as `invalid`, as is a name too
    // long to be a C string of path_limit bytes.
    if (name.count == 0 || name.count >= path_limit) {
        return failure<usize>(Status::invalid);
    }
    for (usize i = 0; i < name.count; ++i) {
        if (name[i] == '=' || name[i] == 0) {
            return failure<usize>(Status::invalid);
        }
    }
    posix::CPath text;
    Status converted = posix::c_path(name, text);
    if (converted != Status::ok) {
        return failure<usize>(Status::invalid);
    }
    const char* value = foreign::getenv(text.text);
    if (value == nullptr) {
        return failure<usize>(Status::missing);
    }
    usize length = 0;
    while (value[length] != 0) {
        length = length + 1;
    }
    if (length > storage.count) {
        return failure<usize>(Status::limit, length);
    }
    if (length != 0) {
        __builtin_memcpy(storage.data, value, length);
    }
    return success(length);
}

Result<usize> current_directory(MutableBytes storage) {
    // getcwd needs room for the terminator, which the caller's storage need
    // not have: the path goes through a local buffer of path_limit bytes. A
    // directory longer than any MIR path is `unsupported`.
    char text[path_limit];
    if (foreign::getcwd(text, path_limit) == nullptr) {
        int error = posix::last_error();
        if (error == os_facts::erange) {
            return failure<usize>(Status::unsupported);
        }
        return failure<usize>(posix::status_from_error(error));
    }
    usize length = 0;
    while (text[length] != 0) {
        length = length + 1;
    }
    if (length > storage.count) {
        return failure<usize>(Status::limit, length);
    }
    if (length != 0) {
        __builtin_memcpy(storage.data, text, length);
    }
    return success(length);
}

Result<usize> read_in(MutableBytes into) {
    return pipe_read(file_of(0), into);
}

Status write_out(Bytes bytes) {
    return write_all(1, bytes);
}

Status write_err(Bytes bytes) {
    return write_all(2, bytes);
}

void exit(i32 code) {
    foreign::exit(code);
}

} // namespace mir::core::os

// ---- Entry ---------------------------------------------------------------

// The process entry of Linux and macOS. SIGPIPE is ignored so that a write
// to a pipe whose reader has gone returns EPIPE (an `io` status) instead of
// ending the process; children start with it at its default again. The
// arguments are UTF-8 by convention and are wrapped, not copied: each Bytes
// borrows argv's own storage, which lives until the process ends. The
// Span<Bytes> array is reserved and committed (the count is unbounded, so
// not on the stack) and is never released.
int main(int argument_count, char** argument_values) {
    namespace core = ::mir::core;
    namespace os = ::mir::core::os;
    core::usize ignore = static_cast<core::usize>(core::os_facts::sig_ign);
    os::foreign::SignalHandler previous = os::foreign::signal(core::os_facts::sigpipe, reinterpret_cast<os::foreign::SignalHandler>(ignore));
    (void)previous;

    core::usize count = 0;
    if (argument_count > 0) {
        count = static_cast<core::usize>(argument_count);
    }
    core::usize page = os::page_bytes();
    core::Result<core::usize> table_bytes = core::mul(count, sizeof(core::Bytes));
    if (table_bytes.status != core::Status::ok) {
        core::trap(core::Fault::memory, MIR_SITE);
    }
    core::Result<core::usize> reservation = core::align_up(core::maximum(table_bytes.value, page), page);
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
    for (core::usize i = 0; i < count; ++i) {
        const core::u8* text = reinterpret_cast<const core::u8*>(argument_values[i]);
        core::usize length = 0;
        while (text[length] != 0) {
            length = length + 1;
        }
        core::Bytes argument = {text, length};
        table[i] = argument;
    }
    core::Span<core::Bytes> arguments = {table, count};
    return mir_main(arguments);
}
