// mir/boot/seedbuild.cpp: stage 0 of MIR's bootstrap.
//
// Builds modules, programs, tests and tools of MIR from their manifests
// (mir/boot/MANIFEST.md, frozen version 1) with the pinned seed whose words
// and identity mir/boot/seed.lock records. It is compiled by the one seed
// command in mir/boot/seedbuild.sh and runs on x86-64 Linux only.
//
// The file includes no header. Every C library entry point it calls is
// declared below with its glibc x86-64 type, and every constant those calls
// need is written as a named value with its Linux x86-64 source.
//
// Memory: one arena is reserved at start-up and lives until exit. Every
// allocation is fresh memory of anonymous pages, therefore zero-filled; the
// containers below take an all-zero record as their valid empty state and
// rely on that. Nothing is freed.
//
// Order: the log, every archive and every image are functions of the
// manifests, the files they declare and the seed. They do not depend on the
// job count, on completion order, on the source root, on the output root or
// on the time.

using u8 = __UINT8_TYPE__;
using u16 = __UINT16_TYPE__;
using u32 = __UINT32_TYPE__;
using u64 = __UINT64_TYPE__;
using i32 = __INT32_TYPE__;
using i64 = __INT64_TYPE__;
using usize = __SIZE_TYPE__;
using isize = __PTRDIFF_TYPE__;
using uptr = __UINTPTR_TYPE__;

// ============================================================================
// The C library boundary (glibc, x86-64 Linux).

// struct pollfd, <poll.h>.
struct PollRecord {
    int descriptor;
    short events;
    short returned_events;
};

// posix_spawn_file_actions_t, <spawn.h>: {int, int, pointer, int[16]}, 80
// bytes aligned to 8 on glibc x86-64. Opaque here; only glibc touches it.
struct __attribute__((aligned(8))) SpawnFileActions {
    unsigned char opaque[80];
};
static_assert(sizeof(SpawnFileActions) == 80, "posix_spawn_file_actions_t is 80 bytes on glibc x86-64");

// posix_spawnattr_t; always passed as null.
struct SpawnAttributes;

// struct statx_timestamp and struct statx, <linux/stat.h>: 256 bytes.
struct StatxTimestamp {
    i64 seconds;
    u32 nanoseconds;
    i32 reserved;
};

struct Statx {
    u32 mask;
    u32 block_size;
    u64 attributes;
    u32 link_count;
    u32 user;
    u32 group;
    u16 mode;
    u16 spare0;
    u64 inode;
    u64 size;
    u64 blocks;
    u64 attributes_mask;
    StatxTimestamp access_time;
    StatxTimestamp birth_time;
    StatxTimestamp change_time;
    StatxTimestamp modification_time;
    u32 device_major_of_file;
    u32 device_minor_of_file;
    u32 device_major;
    u32 device_minor;
    u64 spare2[14];
};
static_assert(sizeof(Statx) == 256, "struct statx is 256 bytes");

extern "C" {
int open(const char* path, int flags, ...);
int close(int descriptor);
long read(int descriptor, void* buffer, unsigned long count);
long write(int descriptor, const void* buffer, unsigned long count);
int mkdir(const char* path, unsigned int mode);
int rename(const char* from, const char* to);
int unlink(const char* path);
int rmdir(const char* path);
int symlink(const char* target, const char* link_path);
long readlink(const char* path, char* buffer, unsigned long size);
long syscall(long number, ...);
int pipe2(int* descriptors, int flags);
int posix_spawn_file_actions_init(SpawnFileActions* actions);
int posix_spawn_file_actions_destroy(SpawnFileActions* actions);
int posix_spawn_file_actions_adddup2(SpawnFileActions* actions, int descriptor, int new_descriptor);
int posix_spawn_file_actions_addopen(SpawnFileActions* actions, int descriptor, const char* path, int flags,
                                     unsigned int mode);
int posix_spawn_file_actions_addchdir_np(SpawnFileActions* actions, const char* path);
int posix_spawn(int* pid, const char* path, const SpawnFileActions* actions, const SpawnAttributes* attributes,
                char* const* arguments, char* const* environment);
int waitpid(int pid, int* status, int options);
int poll(PollRecord* records, unsigned long count, int timeout);
char* getenv(const char* name);
int* __errno_location();
void* mmap(void* address, unsigned long length, int protection, int flags, int descriptor, long offset);
}

namespace seedbuild {

// Values of the Linux x86-64 ABI: open(2) flags from asm-generic/fcntl.h as
// x86-64 uses them; mmap(2) from asm-generic/mman-common.h; statx(2) and
// getdents64(2) system call numbers from arch/x86/entry/syscalls/syscall_64.tbl;
// AT_* from linux/fcntl.h; STATX_* and S_IF* from linux/stat.h; POLL* from
// asm-generic/poll.h; errno values from asm-generic/errno-base.h; DT_* from
// the getdents64 record's d_type.
constexpr int open_read_only = 00;
constexpr int open_write_only = 01;
constexpr int open_create = 0100;
constexpr int open_truncate = 01000;
constexpr int open_directory = 0200000;
constexpr int open_no_follow = 0400000;
constexpr int open_close_on_exec = 02000000;
constexpr int protection_read = 0x1;
constexpr int protection_write = 0x2;
constexpr int map_private = 0x02;
constexpr int map_anonymous = 0x20;
constexpr int map_no_reserve = 0x4000;
constexpr long syscall_getdents64 = 217;
constexpr long syscall_statx = 332;
constexpr int at_current_directory = -100;
constexpr int at_symlink_no_follow = 0x100;
constexpr unsigned int statx_type = 0x1;
constexpr unsigned int statx_mode = 0x2;
constexpr unsigned int statx_size = 0x200;
constexpr unsigned int mode_type_mask = 0170000;
constexpr unsigned int mode_regular = 0100000;
constexpr unsigned int mode_directory = 0040000;
constexpr unsigned int mode_symlink = 0120000;
constexpr short poll_in = 0x1;
constexpr short poll_error = 0x8;
constexpr short poll_hang_up = 0x10;
constexpr int error_no_entry = 2;
constexpr int error_interrupted = 4;
constexpr int error_exists = 17;
constexpr u8 directory_entry_unknown = 0;
constexpr u8 directory_entry_directory = 4;
constexpr int standard_output = 1;
constexpr int standard_error = 2;

constexpr u32 no_index = 0xffffffffu;

// ============================================================================
// Faults.

// A violated internal invariant or exhausted address space: names the site
// on standard error and stops.
[[noreturn]] void trap(const char* site) {
    usize length = 0;
    while (site[length] != 0) {
        length += 1;
    }
    write(standard_error, "seedbuild: internal fault: ", 27);
    write(standard_error, site, length);
    write(standard_error, "\n", 1);
    __builtin_trap();
}

int last_error() {
    int* location = __errno_location();
    int value = *location;
    return value;
}

// ============================================================================
// Byte views.

// A borrowed run of bytes. Views made by this program point into the arena
// or into string literals, both of which live until exit.
struct Bytes {
    const u8* data;
    usize count;
};

template <usize N>
Bytes literal(const char (&text)[N]) {
    Bytes result = {};
    result.data = reinterpret_cast<const u8*>(text);
    result.count = N - 1;
    return result;
}

Bytes from_c(const char* text) {
    Bytes result = {};
    result.data = reinterpret_cast<const u8*>(text);
    usize length = 0;
    while (text[length] != 0) {
        length += 1;
    }
    result.count = length;
    return result;
}

bool same(Bytes left, Bytes right) {
    if (left.count != right.count) {
        return false;
    }
    if (left.count == 0) {
        return true;
    }
    int order = __builtin_memcmp(left.data, right.data, left.count);
    return order == 0;
}

bool starts_with(Bytes text, Bytes prefix) {
    if (prefix.count > text.count) {
        return false;
    }
    if (prefix.count == 0) {
        return true;
    }
    int order = __builtin_memcmp(text.data, prefix.data, prefix.count);
    return order == 0;
}

bool ends_with(Bytes text, Bytes suffix) {
    if (suffix.count > text.count) {
        return false;
    }
    if (suffix.count == 0) {
        return true;
    }
    int order = __builtin_memcmp(text.data + (text.count - suffix.count), suffix.data, suffix.count);
    return order == 0;
}

Bytes slice(Bytes text, usize from, usize count) {
    Bytes result = {};
    result.data = text.data + from;
    result.count = count;
    return result;
}

Bytes drop_front(Bytes text, usize count) {
    Bytes result = slice(text, count, text.count - count);
    return result;
}

// Index of the first `value` at or after `from`, or text.count.
usize find_byte(Bytes text, u8 value, usize from) {
    usize index = from;
    while (index < text.count && text.data[index] != value) {
        index += 1;
    }
    return index;
}

// Index of the last `value`, or text.count when absent.
usize find_last_byte(Bytes text, u8 value) {
    usize index = text.count;
    while (index > 0) {
        if (text.data[index - 1] == value) {
            return index - 1;
        }
        index -= 1;
    }
    return text.count;
}

// The part of a path before its last '/', or empty.
Bytes directory_part(Bytes path) {
    usize slash = find_last_byte(path, '/');
    if (slash == path.count) {
        Bytes empty = {};
        return empty;
    }
    Bytes result = slice(path, 0, slash);
    return result;
}

// The part of a path after its last '/'.
Bytes file_part(Bytes path) {
    usize slash = find_last_byte(path, '/');
    if (slash == path.count) {
        return path;
    }
    Bytes result = drop_front(path, slash + 1);
    return result;
}

// ============================================================================
// The arena.

struct Arena {
    u8* base;
    usize used;
    usize reserved;
};

// The process's only allocator; constant-initialized, set up by arena_start.
Arena arena = {nullptr, 0, 0};

void arena_start() {
    usize sizes[3] = {usize(1) << 34, usize(1) << 32, usize(1) << 30};
    for (u32 attempt = 0; attempt < 3; attempt += 1) {
        void* base = mmap(nullptr, sizes[attempt], protection_read | protection_write,
                          map_private | map_anonymous | map_no_reserve, -1, 0);
        uptr address = reinterpret_cast<uptr>(base);
        if (address != ~uptr(0)) {
            arena.base = static_cast<u8*>(base);
            arena.reserved = sizes[attempt];
            return;
        }
    }
    trap("arena_start: no address space can be reserved");
}

// Fresh zero-filled storage; traps when the reservation is exhausted.
void* take_bytes(usize bytes, usize alignment) {
    usize start = (arena.used + alignment - 1) & ~(alignment - 1);
    usize end = 0;
    bool overflow = __builtin_add_overflow(start, bytes, &end);
    if (overflow || end > arena.reserved) {
        trap("take_bytes: arena exhausted");
    }
    arena.used = end;
    u8* result = arena.base + start;
    return result;
}

template <typename T>
T* take_array(usize count) {
    usize bytes = 0;
    bool overflow = __builtin_mul_overflow(count, sizeof(T), &bytes);
    if (overflow) {
        trap("take_array: size overflow");
    }
    T* result = static_cast<T*>(take_bytes(bytes, alignof(T)));
    return result;
}

template <typename T>
T* take_one() {
    T* result = take_array<T>(1);
    return result;
}

// ============================================================================
// Growable arrays of trivially copyable records. Growth copies into fresh
// arena storage; a pointer to an element is valid only until the next push.

template <typename T>
struct Vec {
    T* data;
    u32 count;
    u32 capacity;
};

template <typename T>
void vec_reserve(Vec<T>& vector, u32 capacity) {
    if (capacity <= vector.capacity) {
        return;
    }
    u32 grown = vector.capacity < 16 ? 16 : vector.capacity;
    while (grown < capacity) {
        if (grown > 0x40000000u) {
            trap("vec_reserve: capacity limit");
        }
        grown *= 2;
    }
    T* storage = take_array<T>(grown);
    if (vector.count > 0) {
        __builtin_memcpy(static_cast<void*>(storage), static_cast<const void*>(vector.data),
                         sizeof(T) * vector.count);
    }
    vector.data = storage;
    vector.capacity = grown;
}

template <typename T>
void vec_push(Vec<T>& vector, const T& value) {
    T copy = value;  // value may lie in the storage that growth replaces
    if (vector.count == vector.capacity) {
        vec_reserve(vector, vector.count + 1);
    }
    vector.data[vector.count] = copy;
    vector.count += 1;
}

// ============================================================================
// Text building.

struct Text {
    Vec<u8> bytes;
};

void add(Text& text, Bytes part) {
    if (part.count == 0) {
        return;
    }
    if (part.count > 0x10000000u) {
        trap("add: part too large");
    }
    u32 needed = text.bytes.count + u32(part.count);
    vec_reserve(text.bytes, needed);
    __builtin_memcpy(text.bytes.data + text.bytes.count, part.data, part.count);
    text.bytes.count = needed;
}

template <usize N>
void add(Text& text, const char (&part)[N]) {
    add(text, literal(part));
}

void add_byte(Text& text, u8 value) {
    vec_push(text.bytes, value);
}

void add_decimal(Text& text, u64 value) {
    u8 digits[20] = {};
    u32 count = 0;
    u64 rest = value;
    do {
        digits[count] = u8('0' + rest % 10);
        count += 1;
        rest /= 10;
    } while (rest != 0);
    while (count > 0) {
        count -= 1;
        add_byte(text, digits[count]);
    }
}

void add_hex(Text& text, const u8* bytes, usize count) {
    const char* digits = "0123456789abcdef";
    for (usize i = 0; i < count; i += 1) {
        add_byte(text, u8(digits[bytes[i] >> 4]));
        add_byte(text, u8(digits[bytes[i] & 15]));
    }
}

// The text so far, borrowed from the builder's storage.
Bytes text_view(const Text& text) {
    Bytes result = {};
    result.data = text.bytes.data;
    result.count = text.bytes.count;
    return result;
}

// A stable copy of the text, followed in memory by one zero byte.
Bytes finish(const Text& text) {
    u8* storage = take_array<u8>(usize(text.bytes.count) + 1);
    if (text.bytes.count > 0) {
        __builtin_memcpy(storage, text.bytes.data, text.bytes.count);
    }
    Bytes result = {};
    result.data = storage;
    result.count = text.bytes.count;
    return result;
}

// A zero-terminated copy for a C library call.
char* c_string(Bytes text) {
    char* storage = take_array<char>(text.count + 1);
    if (text.count > 0) {
        __builtin_memcpy(storage, text.data, text.count);
    }
    storage[text.count] = 0;
    return storage;
}

Bytes join_path(Bytes left, Bytes right) {
    Text text = {};
    add(text, left);
    add(text, "/");
    add(text, right);
    Bytes result = finish(text);
    return result;
}

Bytes concatenate(Bytes left, Bytes right) {
    Text text = {};
    add(text, left);
    add(text, right);
    Bytes result = finish(text);
    return result;
}

Bytes hex_of(const u8* bytes, usize count) {
    Text text = {};
    add_hex(text, bytes, count);
    Bytes result = finish(text);
    return result;
}

Bytes ascii_folded(Bytes text) {
    u8* storage = take_array<u8>(text.count + 1);
    for (usize i = 0; i < text.count; i += 1) {
        u8 value = text.data[i];
        if (value >= 'A' && value <= 'Z') {
            value = u8(value + ('a' - 'A'));
        }
        storage[i] = value;
    }
    Bytes result = {};
    result.data = storage;
    result.count = text.count;
    return result;
}

// ============================================================================
// Output. Everything the log says goes to standard output in plan order.

bool write_all(int descriptor, Bytes text) {
    usize done = 0;
    while (done < text.count) {
        long written = write(descriptor, text.data + done, text.count - done);
        if (written < 0) {
            if (last_error() == error_interrupted) {
                continue;
            }
            return false;
        }
        done += usize(written);
    }
    return true;
}

void emit(Bytes text) {
    write_all(standard_output, text);
}

void emit_text(const Text& text) {
    emit(text_view(text));
}

void emit_error(Bytes text) {
    write_all(standard_error, text);
}

// ============================================================================
// Name table: byte strings to 32-bit values, open addressing with linear
// probing at a load of at most 7/8, entries in insertion order. Keys are
// borrowed and must outlive the table.

struct NameTable {
    Vec<Bytes> keys;
    Vec<u32> values;
    u32* slots;  // 0 is empty, otherwise entry index + 1
    u32 slot_count;
};

u64 name_hash(Bytes key) {
    u64 hash = 0xcbf29ce484222325ull;
    for (usize i = 0; i < key.count; i += 1) {
        hash ^= key.data[i];
        hash *= 0x100000001b3ull;
    }
    hash ^= hash >> 29;
    hash *= 0xbf58476d1ce4e5b9ull;
    hash ^= hash >> 32;
    return hash;
}

void table_rebuild(NameTable& table, u32 slot_count) {
    table.slots = take_array<u32>(slot_count);
    table.slot_count = slot_count;
    u32 mask = slot_count - 1;
    for (u32 entry = 0; entry < table.keys.count; entry += 1) {
        u32 slot = u32(name_hash(table.keys.data[entry])) & mask;
        while (table.slots[slot] != 0) {
            slot = (slot + 1) & mask;
        }
        table.slots[slot] = entry + 1;
    }
}

bool table_find(const NameTable& table, Bytes key, u32& value) {
    if (table.slot_count == 0) {
        return false;
    }
    u32 mask = table.slot_count - 1;
    u32 slot = u32(name_hash(key)) & mask;
    while (table.slots[slot] != 0) {
        u32 entry = table.slots[slot] - 1;
        if (same(table.keys.data[entry], key)) {
            value = table.values.data[entry];
            return true;
        }
        slot = (slot + 1) & mask;
    }
    return false;
}

// Inserts key with value when absent and returns true; when present leaves
// the table unchanged, stores the existing value in `existing` and returns
// false.
bool table_insert(NameTable& table, Bytes key, u32 value, u32& existing) {
    if (table_find(table, key, existing)) {
        return false;
    }
    vec_push(table.keys, key);
    vec_push(table.values, value);
    u64 needed = u64(table.keys.count) * 8;
    if (needed > u64(table.slot_count) * 7) {
        u32 grown = table.slot_count < 16 ? 16 : table.slot_count * 2;
        while (u64(table.keys.count) * 8 > u64(grown) * 7) {
            grown *= 2;
        }
        table_rebuild(table, grown);
        return true;
    }
    u32 mask = table.slot_count - 1;
    u32 slot = u32(name_hash(key)) & mask;
    while (table.slots[slot] != 0) {
        slot = (slot + 1) & mask;
    }
    table.slots[slot] = table.keys.count;
    return true;
}

// ============================================================================
// Bounded work stack: every traversal that would otherwise recurse uses one.

template <typename T>
struct WorkStack {
    T* data;
    u32 count;
    u32 bound;
};

template <typename T>
WorkStack<T> work_stack(u32 bound) {
    WorkStack<T> stack = {};
    stack.data = take_array<T>(bound);
    stack.bound = bound;
    return stack;
}

// Refuses with false when the stated bound is reached.
template <typename T>
[[nodiscard]] bool stack_push(WorkStack<T>& stack, const T& value) {
    if (stack.count == stack.bound) {
        return false;
    }
    stack.data[stack.count] = value;
    stack.count += 1;
    return true;
}

// ============================================================================
// BLAKE3, unkeyed, scalar, from the published specification. Object keys and
// epochs are the first 16 bytes of the 32-byte output.

constexpr u32 blake3_chunk_start = 1;
constexpr u32 blake3_chunk_end = 2;
constexpr u32 blake3_parent = 4;
constexpr u32 blake3_root = 8;

const u32 blake3_iv[8] = {0x6A09E667u, 0xBB67AE85u, 0x3C6EF372u, 0xA54FF53Au,
                          0x510E527Fu, 0x9B05688Cu, 0x1F83D9ABu, 0x5BE0CD19u};
const u8 blake3_permutation[16] = {2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8};

u32 rotate_right(u32 value, u32 count) {
    u32 result = (value >> count) | (value << (32 - count));
    return result;
}

void blake3_mix(u32* state, u32 a, u32 b, u32 c, u32 d, u32 x, u32 y) {
    state[a] = state[a] + state[b] + x;
    state[d] = rotate_right(state[d] ^ state[a], 16);
    state[c] = state[c] + state[d];
    state[b] = rotate_right(state[b] ^ state[c], 12);
    state[a] = state[a] + state[b] + y;
    state[d] = rotate_right(state[d] ^ state[a], 8);
    state[c] = state[c] + state[d];
    state[b] = rotate_right(state[b] ^ state[c], 7);
}

// The compression function: 16 words out of the chaining value, one block of
// 16 message words, the counter, the block length and the flags.
void blake3_compress(const u32* chaining, const u32* block, u64 counter, u32 block_length, u32 flags,
                     u32* out) {
    u32 state[16] = {};
    for (u32 i = 0; i < 8; i += 1) {
        state[i] = chaining[i];
    }
    state[8] = blake3_iv[0];
    state[9] = blake3_iv[1];
    state[10] = blake3_iv[2];
    state[11] = blake3_iv[3];
    state[12] = u32(counter);
    state[13] = u32(counter >> 32);
    state[14] = block_length;
    state[15] = flags;
    u32 message[16] = {};
    for (u32 i = 0; i < 16; i += 1) {
        message[i] = block[i];
    }
    for (u32 round = 0; round < 7; round += 1) {
        blake3_mix(state, 0, 4, 8, 12, message[0], message[1]);
        blake3_mix(state, 1, 5, 9, 13, message[2], message[3]);
        blake3_mix(state, 2, 6, 10, 14, message[4], message[5]);
        blake3_mix(state, 3, 7, 11, 15, message[6], message[7]);
        blake3_mix(state, 0, 5, 10, 15, message[8], message[9]);
        blake3_mix(state, 1, 6, 11, 12, message[10], message[11]);
        blake3_mix(state, 2, 7, 8, 13, message[12], message[13]);
        blake3_mix(state, 3, 4, 9, 14, message[14], message[15]);
        u32 permuted[16] = {};
        for (u32 i = 0; i < 16; i += 1) {
            permuted[i] = message[blake3_permutation[i]];
        }
        for (u32 i = 0; i < 16; i += 1) {
            message[i] = permuted[i];
        }
    }
    for (u32 i = 0; i < 8; i += 1) {
        out[i] = state[i] ^ state[i + 8];
        out[i + 8] = state[i + 8] ^ chaining[i];
    }
}

void blake3_words(const u8* bytes, u32* words) {
    for (u32 i = 0; i < 16; i += 1) {
        const u8* p = bytes + 4 * i;
        words[i] = u32(p[0]) | (u32(p[1]) << 8) | (u32(p[2]) << 16) | (u32(p[3]) << 24);
    }
}

struct Blake3 {
    u32 chaining[8];        // the current chunk's chaining value
    u64 chunk_counter;      // index of the current chunk
    u8 block[64];           // the current block, zero beyond block_length
    u32 block_length;
    u32 blocks_compressed;  // blocks of the current chunk already compressed
    u32 stack[54 * 8];      // chaining values of completed subtrees
    u32 stack_count;
};

void blake3_begin(Blake3& hasher) {
    for (u32 i = 0; i < 8; i += 1) {
        hasher.chaining[i] = blake3_iv[i];
    }
    hasher.chunk_counter = 0;
    __builtin_memset(hasher.block, 0, 64);
    hasher.block_length = 0;
    hasher.blocks_compressed = 0;
    hasher.stack_count = 0;
}

u32 blake3_start_flag(const Blake3& hasher) {
    u32 flag = hasher.blocks_compressed == 0 ? blake3_chunk_start : 0;
    return flag;
}

void blake3_parent_chaining(const u32* left, const u32* right, u32* out) {
    u32 block[16] = {};
    for (u32 i = 0; i < 8; i += 1) {
        block[i] = left[i];
        block[i + 8] = right[i];
    }
    u32 full[16] = {};
    blake3_compress(blake3_iv, block, 0, 64, blake3_parent, full);
    for (u32 i = 0; i < 8; i += 1) {
        out[i] = full[i];
    }
}

// Completes a full chunk (1024 bytes) and merges completed subtrees.
void blake3_finish_chunk(Blake3& hasher) {
    u32 words[16] = {};
    blake3_words(hasher.block, words);
    u32 full[16] = {};
    blake3_compress(hasher.chaining, words, hasher.chunk_counter, hasher.block_length,
                    blake3_start_flag(hasher) | blake3_chunk_end, full);
    u32 chunk_chaining[8] = {};
    for (u32 i = 0; i < 8; i += 1) {
        chunk_chaining[i] = full[i];
    }
    u64 total_chunks = hasher.chunk_counter + 1;
    while ((total_chunks & 1) == 0) {
        if (hasher.stack_count == 0) {
            trap("blake3: subtree stack underflow");
        }
        hasher.stack_count -= 1;
        u32 merged[8] = {};
        blake3_parent_chaining(hasher.stack + 8 * hasher.stack_count, chunk_chaining, merged);
        for (u32 i = 0; i < 8; i += 1) {
            chunk_chaining[i] = merged[i];
        }
        total_chunks >>= 1;
    }
    if (hasher.stack_count == 54) {
        trap("blake3: subtree stack overflow");
    }
    for (u32 i = 0; i < 8; i += 1) {
        hasher.stack[8 * hasher.stack_count + i] = chunk_chaining[i];
        hasher.chaining[i] = blake3_iv[i];
    }
    hasher.stack_count += 1;
    hasher.chunk_counter += 1;
    __builtin_memset(hasher.block, 0, 64);
    hasher.block_length = 0;
    hasher.blocks_compressed = 0;
}

void blake3_update(Blake3& hasher, const u8* bytes, usize count) {
    usize done = 0;
    while (done < count) {
        u32 chunk_length = hasher.blocks_compressed * 64 + hasher.block_length;
        if (chunk_length == 1024) {
            blake3_finish_chunk(hasher);
        }
        if (hasher.block_length == 64) {
            u32 words[16] = {};
            blake3_words(hasher.block, words);
            u32 full[16] = {};
            blake3_compress(hasher.chaining, words, hasher.chunk_counter, 64, blake3_start_flag(hasher), full);
            for (u32 i = 0; i < 8; i += 1) {
                hasher.chaining[i] = full[i];
            }
            hasher.blocks_compressed += 1;
            __builtin_memset(hasher.block, 0, 64);
            hasher.block_length = 0;
        }
        usize room = 64 - hasher.block_length;
        usize take = count - done < room ? count - done : room;
        __builtin_memcpy(hasher.block + hasher.block_length, bytes + done, take);
        hasher.block_length += u32(take);
        done += take;
    }
}

void blake3_finish(const Blake3& hasher, u8* out32) {
    u32 input_chaining[8] = {};
    u32 block[16] = {};
    u64 counter = hasher.chunk_counter;
    u32 block_length = hasher.block_length;
    u32 flags = blake3_start_flag(hasher) | blake3_chunk_end;
    for (u32 i = 0; i < 8; i += 1) {
        input_chaining[i] = hasher.chaining[i];
    }
    blake3_words(hasher.block, block);
    u32 remaining = hasher.stack_count;
    while (remaining > 0) {
        remaining -= 1;
        u32 full[16] = {};
        blake3_compress(input_chaining, block, counter, block_length, flags, full);
        for (u32 i = 0; i < 8; i += 1) {
            block[i] = hasher.stack[8 * remaining + i];
            block[i + 8] = full[i];
            input_chaining[i] = blake3_iv[i];
        }
        counter = 0;
        block_length = 64;
        flags = blake3_parent;
    }
    u32 root[16] = {};
    blake3_compress(input_chaining, block, 0, block_length, flags | blake3_root, root);
    for (u32 i = 0; i < 8; i += 1) {
        out32[4 * i] = u8(root[i]);
        out32[4 * i + 1] = u8(root[i] >> 8);
        out32[4 * i + 2] = u8(root[i] >> 16);
        out32[4 * i + 3] = u8(root[i] >> 24);
    }
}

// One length-prefixed field, so that concatenations cannot collide.
void hash_field(Blake3& hasher, Bytes field) {
    u8 length[8] = {};
    u64 count = field.count;
    for (u32 i = 0; i < 8; i += 1) {
        length[i] = u8(count >> (8 * i));
    }
    blake3_update(hasher, length, 8);
    blake3_update(hasher, field.data, field.count);
}

// ============================================================================
// Files.

enum class FileKind : u8 { missing, regular, directory, symlink, other };

// The kind of the file at `path`, not following a final symbolic link.
FileKind file_kind(const char* path) {
    Statx record = {};
    long result = syscall(syscall_statx, long(at_current_directory), reinterpret_cast<long>(path),
                          long(at_symlink_no_follow), long(statx_type | statx_mode | statx_size),
                          reinterpret_cast<long>(&record));
    if (result != 0) {
        return FileKind::missing;
    }
    unsigned int type = static_cast<unsigned int>(record.mode) & mode_type_mask;
    if (type == mode_regular) {
        return FileKind::regular;
    }
    if (type == mode_directory) {
        return FileKind::directory;
    }
    if (type == mode_symlink) {
        return FileKind::symlink;
    }
    return FileKind::other;
}

FileKind file_kind_of(Bytes path) {
    char* text = c_string(path);
    FileKind kind = file_kind(text);
    return kind;
}

enum class ReadResult : u8 { ok, missing, too_large, failed };

// Reads the whole file at `path`, following links, into fresh storage;
// refuses a file longer than `limit` bytes. On failure `out` is empty.
ReadResult read_file(Bytes path, usize limit, Bytes& out) {
    Bytes empty = {};
    out = empty;
    int descriptor = open(c_string(path), open_read_only | open_close_on_exec);
    if (descriptor < 0) {
        ReadResult result = last_error() == error_no_entry ? ReadResult::missing : ReadResult::failed;
        return result;
    }
    Vec<u8> content = {};
    for (;;) {
        u32 chunk = 1u << 20;
        if (usize(content.count) > limit) {
            close(descriptor);
            return ReadResult::too_large;
        }
        vec_reserve(content, content.count + chunk);
        long count = read(descriptor, content.data + content.count, chunk);
        if (count < 0) {
            if (last_error() == error_interrupted) {
                continue;
            }
            close(descriptor);
            return ReadResult::failed;
        }
        if (count == 0) {
            break;
        }
        content.count += u32(count);
    }
    close(descriptor);
    if (usize(content.count) > limit) {
        return ReadResult::too_large;
    }
    out.data = content.data;
    out.count = content.count;
    return ReadResult::ok;
}

// Creates every directory of an absolute path; existing ones are kept.
bool make_directories(Bytes path) {
    for (usize i = 1; i <= path.count; i += 1) {
        if (i == path.count || path.data[i] == '/') {
            Bytes prefix = slice(path, 0, i);
            int result = mkdir(c_string(prefix), 0755);
            if (result != 0 && last_error() != error_exists) {
                return false;
            }
        }
    }
    return true;
}

bool make_link(Bytes target, Bytes link_path) {
    int result = symlink(c_string(target), c_string(link_path));
    return result == 0;
}

bool rename_path(Bytes from, Bytes to) {
    int result = rename(c_string(from), c_string(to));
    return result == 0;
}

void unlink_path(Bytes path) {
    unlink(c_string(path));
}

// getdents64 record: d_ino u64 at 0, d_off i64 at 8, d_reclen u16 at 16,
// d_type u8 at 18, d_name zero-terminated at 19.
struct DirectoryReader {
    int descriptor;
    u8* buffer;
    long filled;
    long offset;
};

constexpr u32 directory_buffer_bytes = 1u << 16;

bool directory_open(Bytes path, DirectoryReader& reader) {
    reader.descriptor = open(c_string(path), open_read_only | open_directory | open_close_on_exec | open_no_follow);
    reader.buffer = take_array<u8>(directory_buffer_bytes);
    reader.filled = 0;
    reader.offset = 0;
    return reader.descriptor >= 0;
}

// The next entry other than "." and ".."; false at the end or on failure.
bool directory_next(DirectoryReader& reader, Bytes& name, u8& type) {
    for (;;) {
        if (reader.offset >= reader.filled) {
            long count = syscall(syscall_getdents64, long(reader.descriptor), reinterpret_cast<long>(reader.buffer),
                                 long(directory_buffer_bytes));
            if (count <= 0) {
                return false;
            }
            reader.filled = count;
            reader.offset = 0;
        }
        const u8* record = reader.buffer + reader.offset;
        u16 record_length = u16(record[16] | (u16(record[17]) << 8));
        type = record[18];
        const char* entry_name = reinterpret_cast<const char*>(record + 19);
        reader.offset += record_length;
        Bytes borrowed = from_c(entry_name);
        bool dot = same(borrowed, literal("."));
        bool dot_dot = same(borrowed, literal(".."));
        if (!dot && !dot_dot) {
            // the name points into the reusable buffer; keep a copy
            Text copy = {};
            add(copy, borrowed);
            name = finish(copy);
            return true;
        }
    }
}

void directory_close(DirectoryReader& reader) {
    if (reader.descriptor >= 0) {
        close(reader.descriptor);
    }
    reader.descriptor = -1;
}

constexpr u32 tree_depth_bound = 4096;

// Removes `path` and everything beneath it without following links; a
// missing path succeeds. Only paths under the output root are passed here.
bool remove_tree(Bytes path) {
    FileKind kind = file_kind_of(path);
    if (kind == FileKind::missing) {
        return true;
    }
    if (kind != FileKind::directory) {
        int result = unlink(c_string(path));
        return result == 0;
    }
    WorkStack<Bytes> stack = work_stack<Bytes>(tree_depth_bound);
    if (!stack_push(stack, path)) {
        return false;
    }
    while (stack.count > 0) {
        Bytes directory = stack.data[stack.count - 1];
        DirectoryReader reader = {};
        if (!directory_open(directory, reader)) {
            return false;
        }
        bool pushed = false;
        Bytes name = {};
        u8 type = 0;
        while (directory_next(reader, name, type)) {
            Bytes child = join_path(directory, name);
            bool is_directory = type == directory_entry_directory;
            if (type == directory_entry_unknown) {
                is_directory = file_kind_of(child) == FileKind::directory;
            }
            if (is_directory) {
                if (!stack_push(stack, child)) {
                    directory_close(reader);
                    return false;
                }
                pushed = true;
            } else if (unlink(c_string(child)) != 0) {
                directory_close(reader);
                return false;
            }
        }
        directory_close(reader);
        if (!pushed) {
            if (rmdir(c_string(directory)) != 0) {
                return false;
            }
            stack.count -= 1;
        }
    }
    return true;
}

// Every entry beneath `root`, as paths relative to it: directories into
// `directories`, everything else into `others`. Links are not followed.
bool walk_tree(Bytes root, Vec<Bytes>& directories, Vec<Bytes>& others) {
    WorkStack<Bytes> stack = work_stack<Bytes>(tree_depth_bound);
    Bytes top = {};
    if (!stack_push(stack, top)) {
        return false;
    }
    while (stack.count > 0) {
        stack.count -= 1;
        Bytes relative = stack.data[stack.count];
        Bytes absolute = relative.count == 0 ? root : join_path(root, relative);
        DirectoryReader reader = {};
        if (!directory_open(absolute, reader)) {
            return false;
        }
        Bytes name = {};
        u8 type = 0;
        while (directory_next(reader, name, type)) {
            Bytes child = relative.count == 0 ? name : join_path(relative, name);
            bool is_directory = type == directory_entry_directory;
            if (type == directory_entry_unknown) {
                is_directory = file_kind_of(join_path(root, child)) == FileKind::directory;
            }
            if (is_directory) {
                vec_push(directories, child);
                if (!stack_push(stack, child)) {
                    directory_close(reader);
                    return false;
                }
            } else {
                vec_push(others, child);
            }
        }
        directory_close(reader);
    }
    return true;
}

// Copies a file's bytes to `to` through a temporary sibling, mode 0444.
bool copy_file(Bytes from, Bytes to) {
    Bytes content = {};
    ReadResult result = read_file(from, usize(1) << 30, content);
    if (result != ReadResult::ok) {
        return false;
    }
    Bytes temporary = concatenate(to, literal(".new"));
    unlink_path(temporary);
    int descriptor = open(c_string(temporary), open_write_only | open_create | open_truncate | open_close_on_exec,
                          0444u);
    if (descriptor < 0) {
        return false;
    }
    bool written = write_all(descriptor, content);
    close(descriptor);
    if (!written) {
        return false;
    }
    bool renamed = rename_path(temporary, to);
    return renamed;
}

Bytes current_directory() {
    char* buffer = take_array<char>(4097);
    long count = readlink("/proc/self/cwd", buffer, 4096);
    if (count <= 0) {
        trap("current_directory: /proc/self/cwd is unreadable");
    }
    Bytes result = {};
    result.data = reinterpret_cast<const u8*>(buffer);
    result.count = usize(count);
    return result;
}

// Resolves "." and ".." segments and repeated '/' lexically. A relative path
// that climbs above its start fails.
bool normalize_lexical(Bytes path, Bytes& out) {
    bool absolute = path.count > 0 && path.data[0] == '/';
    Vec<Bytes> segments = {};
    usize start = 0;
    while (start <= path.count) {
        usize end = find_byte(path, '/', start);
        Bytes segment = slice(path, start, end - start);
        bool skip = segment.count == 0 || same(segment, literal("."));
        if (skip) {
            start = end + 1;
            continue;
        }
        if (same(segment, literal(".."))) {
            if (segments.count == 0) {
                if (!absolute) {
                    return false;
                }
            } else {
                segments.count -= 1;
            }
        } else {
            vec_push(segments, segment);
        }
        start = end + 1;
    }
    Text text = {};
    for (u32 i = 0; i < segments.count; i += 1) {
        if (absolute || i > 0) {
            add(text, "/");
        }
        add(text, segments.data[i]);
    }
    if (absolute && segments.count == 0) {
        add(text, "/");
    }
    out = finish(text);
    return true;
}

// ============================================================================
// The plan's table of programs (planning/MIR.md, section 4): the folder name
// of each program, numbered by position from 1, and the programs it admits
// as parents as a bit set (bit n-1 for program n). Every admitted parent has
// a lower number; check_program_table confirms it at start-up.

struct ProgramRow {
    const char* name;
    u32 parents;
};

constexpr u32 bit(u32 number) {
    return 1u << (number - 1);
}

constexpr u32 bits_from_to(u32 first, u32 last) {
    u32 set = 0;
    for (u32 n = first; n <= last; n += 1) {
        set |= bit(n);
    }
    return set;
}

constexpr u32 program_count = 30;

const ProgramRow program_rows[program_count] = {
    {"core", 0},
    {"boot", bit(1)},
    {"order", bit(1)},
    {"base", bit(1) | bit(3)},
    {"cache", bit(1) | bit(3) | bit(4)},
    {"object", bit(1)},
    {"insn", bit(1) | bit(6)},
    {"link", bit(1) | bit(6) | bit(7)},
    {"front", bit(1) | bit(3) | bit(4) | bit(6)},
    {"tree", bit(1) | bit(3) | bit(4) | bit(6) | bit(9)},
    {"parse", bit(1) | bit(9) | bit(10)},
    {"abi", bit(1) | bit(3) | bit(4) | bit(6) | bit(10)},
    {"sema", bit(1) | bit(3) | bit(4) | bit(9) | bit(10) | bit(11) | bit(12)},
    {"express", bit(1) | bit(3) | bit(4) | bit(9) | bit(10) | bit(11) | bit(12) | bit(13)},
    {"eval", bit(1) | bit(3) | bit(4) | bit(10) | bit(12) | bit(13) | bit(14)},
    {"template", bit(1) | bit(3) | bit(4) | bit(10) | bit(13) | bit(14) | bit(15)},
    {"ir", bit(1) | bit(6)},
    {"lower", bit(1) | bit(3) | bit(4) | bit(6) | bit(10) | bit(12) | bit(17)},
    {"opt", bit(1) | bit(3) | bit(4) | bit(17)},
    {"mach", bit(1) | bit(3) | bit(4) | bit(6) | bit(7) | bit(17)},
    {"priroda", bit(1) | bit(3) | bit(4) | bit(20)},
    {"emit", bit(1) | bit(3) | bit(4) | bit(6) | bit(7) | bit(17) | bit(20) | bit(21)},
    {"runtime", bit(1) | bit(8) | bit(22)},
    {"driver", bit(1) | bits_from_to(3, 23)},
    {"build", bit(1) | bit(3) | bit(4) | bit(5) | bit(24)},
    {"facts", bit(1) | bit(3) | bit(4) | bit(10)},
    {"lint", bit(1) | bit(3) | bit(4) | bit(10) | bit(26)},
    {"forensics", bit(1) | bit(3) | bit(4) | bit(6) | bit(7) | bit(8) | bit(17) | bit(24)},
    {"port", bit(25)},
    {"docs", 0},
};

void check_program_table() {
    for (u32 n = 1; n <= program_count; n += 1) {
        u32 parents = program_rows[n - 1].parents;
        u32 allowed = n == 1 ? 0 : bits_from_to(1, n - 1);
        if ((parents & ~allowed) != 0) {
            trap("program table: a parent is not numbered below its user");
        }
    }
}

// The plan number of a program name, or 0.
u32 program_number(Bytes name) {
    for (u32 n = 1; n <= program_count; n += 1) {
        if (same(name, from_c(program_rows[n - 1].name))) {
            return n;
        }
    }
    return 0;
}

bool admits_parent(u32 user, u32 parent) {
    if (user == 0 || parent == 0 || parent > program_count) {
        return false;
    }
    bool admitted = (program_rows[user - 1].parents & bit(parent)) != 0;
    return admitted;
}

// ============================================================================
// Targets.

enum class Os : u8 { any, os_linux, os_macos, os_windows };
enum class Arch : u8 { any, arch_x86_64, arch_aarch64 };

struct TargetRow {
    const char* name;
    Arch arch;
    Os os;
    const char* archive_format;   // llvm-ar --format
    const char* dlltool_machine;  // llvm-dlltool -m, Windows only
    const char* image_suffix;
};

constexpr u32 target_count = 6;
constexpr u32 host_target = 0;     // x86_64-linux, the machine the builder runs on
constexpr u32 emulated_target = 1; // aarch64-linux, run under qemu-aarch64

const TargetRow target_rows[target_count] = {
    {"x86_64-linux", Arch::arch_x86_64, Os::os_linux, "gnu", "", ""},
    {"aarch64-linux", Arch::arch_aarch64, Os::os_linux, "gnu", "", ""},
    {"x86_64-macos", Arch::arch_x86_64, Os::os_macos, "darwin", "", ""},
    {"aarch64-macos", Arch::arch_aarch64, Os::os_macos, "darwin", "", ""},
    {"x86_64-windows", Arch::arch_x86_64, Os::os_windows, "coff", "i386:x86-64", ".exe"},
    {"aarch64-windows", Arch::arch_aarch64, Os::os_windows, "coff", "arm64", ".exe"},
};

u32 target_number(Bytes name) {
    for (u32 t = 0; t < target_count; t += 1) {
        if (same(name, from_c(target_rows[t].name))) {
            return t;
        }
    }
    return no_index;
}

bool condition_applies(Os os, Arch arch, u32 target) {
    bool os_matches = os == Os::any || os == target_rows[target].os;
    bool arch_matches = arch == Arch::any || arch == target_rows[target].arch;
    return os_matches && arch_matches;
}

// ============================================================================
// Errors, by the stable names of MANIFEST.md section 4.

enum class Error : u8 {
    manifest_missing,
    limit,
    byte_order_mark,
    bad_utf8,
    bad_byte,
    bad_space,
    missing_final_lf,
    unknown_keyword,
    missing_program,
    misplaced_record,
    bad_arguments,
    bad_name,
    bad_path,
    bad_extension,
    program_folder_mismatch,
    unknown_program,
    program_not_parent,
    parent_program_invalid,
    qualified_own_program,
    duplicate_name,
    empty_block,
    header_outside_interface,
    source_in_include,
    link_without_os,
    path_missing,
    path_not_regular,
    path_through_link,
    path_duplicate,
    path_case_collision,
    include_name_collision,
    duplicate_output,
    unknown_block,
    not_a_module,
    not_a_tool,
    declared_later,
    self_parent,
    duplicate_reference,
    cycle,
    tool_depends_on_user,
    tool_not_host_buildable,
    unsupported_target,
    empty_for_target,
    compile_failed,
    outside_view,
    generate_failed,
    generate_output_missing,
    generate_output_extra,
    archive_failed,
    import_library_failed,
    link_failed,
    test_failed,
    none,
};

const char* const error_names[] = {
    "manifest-missing",
    "limit",
    "byte-order-mark",
    "bad-utf8",
    "bad-byte",
    "bad-space",
    "missing-final-lf",
    "unknown-keyword",
    "missing-program",
    "misplaced-record",
    "bad-arguments",
    "bad-name",
    "bad-path",
    "bad-extension",
    "program-folder-mismatch",
    "unknown-program",
    "program-not-parent",
    "parent-program-invalid",
    "qualified-own-program",
    "duplicate-name",
    "empty-block",
    "header-outside-interface",
    "source-in-include",
    "link-without-os",
    "path-missing",
    "path-not-regular",
    "path-through-link",
    "path-duplicate",
    "path-case-collision",
    "include-name-collision",
    "duplicate-output",
    "unknown-block",
    "not-a-module",
    "not-a-tool",
    "declared-later",
    "self-parent",
    "duplicate-reference",
    "cycle",
    "tool-depends-on-user",
    "tool-not-host-buildable",
    "unsupported-target",
    "empty-for-target",
    "compile-failed",
    "outside-view",
    "generate-failed",
    "generate-output-missing",
    "generate-output-extra",
    "archive-failed",
    "import-library-failed",
    "link-failed",
    "test-failed",
};
static_assert(sizeof(error_names) / sizeof(error_names[0]) == u32(Error::none), "one name per error");

Bytes error_name(Error error) {
    Bytes result = from_c(error_names[u32(error)]);
    return result;
}

// ============================================================================
// The manifest model.

enum class BlockKind : u8 { module, test, tool };

enum class RecordKind : u8 { header, source, link, link_word, parent, uses, data, generate };

// What a declared or generated file is to the builder.
enum class FileRole : u8 {
    none,
    public_header,   // header record, or generated .hpp/.h
    compile_cpp,     // .cpp
    compile_c,       // .c
    compile_asm,     // .S
    private_header,  // source record ending in .hpp/.h
    link_tbd,
    link_def,
    data,
};

bool is_compiled(FileRole role) {
    return role == FileRole::compile_cpp || role == FileRole::compile_c || role == FileRole::compile_asm;
}

enum class Stage : u8 { none, ready, failed, empty };

// One record of a manifest after `program`. Fields not named for a kind are
// zero for it.
struct Record {
    RecordKind kind;
    FileRole role;            // header, source, link, data
    Os os;                    // source, link, link-word
    Arch arch;
    u32 line;
    u32 block;                // owning block
    Bytes text;               // the record as written
    Bytes argument;           // path; link word; reference text (generate: tool)
    Bytes reference_program;  // parent, uses, generate: empty when unqualified
    Bytes reference_name;
    u32 target_block;         // resolved reference, no_index until resolved
    u32 file;                 // header, source, link, data: index in State::files
    u32 first_input;          // generate: into State::generate_inputs
    u32 input_count;
    u32 first_output;         // generate: into State::generate_outputs
    u32 output_count;
    u32 ordinal;              // generate: 1-based position among the module's generate records
    Stage generate_stage;     // generate: outputs stored under generate_key
    u8 generate_key[16];
};

struct GenerateInput {
    Bytes path;
    u32 file;
};

struct GenerateOutput {
    Bytes name;
    FileRole role;  // compile_* or public_header
};

struct Block {
    BlockKind kind;
    u32 program;      // plan number
    Bytes name;
    Bytes qualified;  // <program>.<name>
    Bytes text;       // the opener as written
    u32 line;
    u32 first_record;
    u32 record_count;
    u32 sequence;     // position in the global module sequence
};

struct Program {
    u32 number;
    Bytes name;
    Bytes folder;         // absolute R/mir/<name>
    Bytes manifest_name;  // mir/<name>/mir.manifest
    bool reached;
    bool loaded;
    bool syntax_valid;
    bool valid;
    u32 first_block;
    u32 block_count;
    NameTable blocks;     // block name to block index
};

struct Diagnostic {
    u32 program;
    u32 line;
    u32 order;
    Error error;
    Bytes record;
};

struct FileEntry {
    Bytes path;  // absolute
    bool digested;
    bool unreadable;
    u8 digest[32];
};

enum class Command : u8 { build, test, list, epochs };

struct Options {
    Command command;
    u32 target;
    bool sanitize;
    bool clean;
    u32 jobs;
    Bytes out;
    Bytes root;
    Bytes filter;
    bool has_filter;
    bool has_out;
    bool has_root;
    Vec<Bytes> names;
};

constexpr u32 whole_program = no_index;
constexpr u32 unresolved_block = no_index - 1;

struct Request {
    u32 program;
    u32 block;  // whole_program, or a block index
};

// The words of one target from seed.lock.
struct TargetWords {
    bool has_compile;
    bool has_link;
    bool has_link_sanitize;
    Vec<Bytes> compile;
    Vec<Bytes> link;
    Vec<Bytes> link_sanitize;
    Bytes resource_share;  // <resource-dir>/share/, from the compile words
    Bytes sysroot;         // --sysroot= value
};

struct SeedLock {
    TargetWords targets[target_count];
    Bytes identity;
};

struct Item {
    u32 block;
    Bytes name;  // view-relative source name
    FileRole role;
    u8 key[16];
    Stage stage;
};

struct ViewEntry {
    Bytes name;
    u32 file;
};

// One output tree, OUT/<target>[-sanitize]. Per-block arrays are indexed by
// block index; stages start at none.
struct Tree {
    u32 target;
    bool sanitize;
    Bytes name;
    Bytes directory;
    bool* prepared;
    bool* prepare_failed;
    u32* item_first;
    u32* item_count;
    NameTable* view_names;
    Stage* archive;
    Stage* image;
    Bytes* image_relative;
    bool* generated_placed;
    Stage library[31];
    Vec<Item> items;
    NameTable implib_index;
    Vec<Stage> implib_stage;
    Vec<Bytes> implib_relative;
    u32 compiled;
    u32 reused;
    u32 failed;
};

struct Job {
    const char* program;
    char** arguments;
    char** environment;
    const char* directory;
    Bytes command;  // the working directory and words, for reports
    Vec<u8> output;
    bool output_truncated;
    bool started;
    int start_error;
    int status;
    int pid;
    int descriptor;
};

constexpr u32 manifest_limit = 1u << 20;
constexpr u32 line_limit = 4096;
constexpr u32 name_limit = 64;
constexpr u32 path_limit = 1024;
constexpr u32 segment_limit = 255;
constexpr u32 block_limit = 4096;
constexpr u32 record_limit = 4096;
constexpr u32 generate_limit = 256;
constexpr u32 diagnostic_limit = 10000;
constexpr u32 job_output_limit = 1u << 23;
constexpr u32 read_buffer_bytes = 1u << 16;

struct State {
    Options options;
    Bytes root;  // absolute R
    Bytes out;   // absolute OUT
    Bytes seed;  // MIR_SEED
    Bytes home;
    Program programs[program_count + 1];
    Vec<Block> blocks;
    Vec<Record> records;
    Vec<GenerateInput> generate_inputs;
    Vec<GenerateOutput> generate_outputs;
    Vec<Diagnostic> diagnostics;
    u32 diagnostic_overflow;
    Vec<FileEntry> files;
    NameTable file_index;
    Vec<u32> sequence;    // block indices in global module sequence
    u32 closure_words;    // u64 words per closure row
    u64* closures;        // one row per block, bits by sequence position
    SeedLock lock;
    Bytes* words;         // scratch for splitting one manifest line
    u8* read_buffer;
    NameTable compiled_keys;  // object keys compiled in this run
    Tree* trees[2 * target_count];
};

// ============================================================================
// Diagnostics.

void report(State& state, u32 program, u32 line, Error error, Bytes record) {
    if (state.diagnostics.count >= diagnostic_limit) {
        state.diagnostic_overflow += 1;
        return;
    }
    Diagnostic diagnostic = {};
    diagnostic.program = program;
    diagnostic.line = line;
    diagnostic.order = state.diagnostics.count;
    diagnostic.error = error;
    diagnostic.record = record;
    vec_push(state.diagnostics, diagnostic);
}

u32 diagnostic_total(const State& state) {
    u32 total = state.diagnostics.count + state.diagnostic_overflow;
    return total;
}

bool diagnostic_before(const Diagnostic& left, const Diagnostic& right) {
    if (left.program != right.program) {
        return left.program < right.program;
    }
    if (left.line != right.line) {
        return left.line < right.line;
    }
    return left.order < right.order;
}

// A record as written, with bytes outside printable ASCII shown as \xHH.
void add_escaped(Text& text, Bytes record) {
    const char* digits = "0123456789abcdef";
    for (usize i = 0; i < record.count; i += 1) {
        u8 value = record.data[i];
        if (value >= 0x20 && value < 0x7f && value != '\\') {
            add_byte(text, value);
        } else {
            add(text, "\\x");
            add_byte(text, u8(digits[value >> 4]));
            add_byte(text, u8(digits[value & 15]));
        }
    }
}

// Prints every diagnostic ordered by program number, then line.
void print_diagnostics(State& state) {
    u32 count = state.diagnostics.count;
    u32* order = take_array<u32>(usize(count) + 1);
    for (u32 i = 0; i < count; i += 1) {
        order[i] = i;
    }
    // insertion sort; the count is bounded by diagnostic_limit
    for (u32 i = 1; i < count; i += 1) {
        u32 moving = order[i];
        u32 j = i;
        while (j > 0 && diagnostic_before(state.diagnostics.data[moving], state.diagnostics.data[order[j - 1]])) {
            order[j] = order[j - 1];
            j -= 1;
        }
        order[j] = moving;
    }
    for (u32 i = 0; i < count; i += 1) {
        const Diagnostic& diagnostic = state.diagnostics.data[order[i]];
        Text text = {};
        add(text, state.programs[diagnostic.program].manifest_name);
        add(text, ":");
        add_decimal(text, diagnostic.line);
        add(text, ": ");
        add(text, error_name(diagnostic.error));
        if (diagnostic.record.count > 0) {
            add(text, ": ");
            add_escaped(text, diagnostic.record);
        }
        add(text, "\n");
        emit_text(text);
    }
    if (state.diagnostic_overflow > 0) {
        Text text = {};
        add(text, "seedbuild: ");
        add_decimal(text, state.diagnostic_overflow);
        add(text, " further errors not shown\n");
        emit_text(text);
    }
}

// ============================================================================
// Lexical rules (MANIFEST.md sections 1 and 2.1).

// Length of the UTF-8 sequence at `at` (2 to 4), or 0 when it is not one
// (RFC 3629).
usize utf8_length(Bytes text, usize at) {
    usize left = text.count - at;
    u8 first = text.data[at];
    usize length = 0;
    u8 low = 0x80;
    u8 high = 0xbf;
    if (first >= 0xc2 && first <= 0xdf) {
        length = 2;
    } else if (first == 0xe0) {
        length = 3;
        low = 0xa0;
    } else if ((first >= 0xe1 && first <= 0xec) || first == 0xee || first == 0xef) {
        length = 3;
    } else if (first == 0xed) {
        length = 3;
        high = 0x9f;
    } else if (first == 0xf0) {
        length = 4;
        low = 0x90;
    } else if (first >= 0xf1 && first <= 0xf3) {
        length = 4;
    } else if (first == 0xf4) {
        length = 4;
        high = 0x8f;
    } else {
        return 0;
    }
    if (left < length) {
        return 0;
    }
    u8 second = text.data[at + 1];
    if (second < low || second > high) {
        return 0;
    }
    for (usize i = 2; i < length; i += 1) {
        u8 tail = text.data[at + i];
        if (tail < 0x80 || tail > 0xbf) {
            return 0;
        }
    }
    return length;
}

// Checks the bytes of one line: a comment admits tab and printable ASCII, a
// record admits space and printable ASCII except '#'; both admit UTF-8.
Error check_line_bytes(Bytes line, bool comment) {
    usize i = 0;
    while (i < line.count) {
        u8 value = line.data[i];
        if (value >= 0x80) {
            usize length = utf8_length(line, i);
            if (length == 0) {
                return Error::bad_utf8;
            }
            i += length;
            continue;
        }
        bool admitted = false;
        if (comment) {
            admitted = value == 0x09 || (value >= 0x20 && value <= 0x7e);
        } else {
            admitted = value == 0x20 || (value >= 0x21 && value <= 0x7e && value != '#');
        }
        if (!admitted) {
            return Error::bad_byte;
        }
        i += 1;
    }
    return Error::none;
}

bool is_name(Bytes word) {
    if (word.count == 0 || word.count > name_limit) {
        return false;
    }
    if (word.data[0] < 'a' || word.data[0] > 'z') {
        return false;
    }
    for (usize i = 1; i < word.count; i += 1) {
        u8 value = word.data[i];
        bool lower = value >= 'a' && value <= 'z';
        bool digit = value >= '0' && value <= '9';
        if (!lower && !digit && value != '_') {
            return false;
        }
    }
    return true;
}

bool parse_reference(Bytes word, Bytes& program, Bytes& name) {
    usize dot = find_byte(word, '.', 0);
    Bytes empty = {};
    if (dot == word.count) {
        program = empty;
        name = word;
        return is_name(word);
    }
    program = slice(word, 0, dot);
    name = drop_front(word, dot + 1);
    return is_name(program) && is_name(name);
}

// A path relative to its manifest (section 2.1): no empty, "." or ".."
// segment, no leading '/' or '-', no '\', within the length limits. The
// line check has already excluded '#', space and control bytes.
bool is_path(Bytes path) {
    if (path.count == 0 || path.count > path_limit) {
        return false;
    }
    if (path.data[0] == '/' || path.data[0] == '-') {
        return false;
    }
    usize start = 0;
    while (start <= path.count) {
        usize end = find_byte(path, '/', start);
        Bytes segment = slice(path, start, end - start);
        if (segment.count == 0 || segment.count > segment_limit) {
            return false;
        }
        if (same(segment, literal(".")) || same(segment, literal(".."))) {
            return false;
        }
        for (usize i = 0; i < segment.count; i += 1) {
            if (segment.data[i] == '\\') {
                return false;
            }
        }
        start = end + 1;
    }
    return true;
}

bool is_file_name(Bytes name) {
    bool valid = is_path(name) && find_byte(name, '/', 0) == name.count;
    return valid;
}

FileRole role_by_extension(Bytes path, bool header_is_public) {
    if (ends_with(path, literal(".cpp"))) {
        return FileRole::compile_cpp;
    }
    if (ends_with(path, literal(".c"))) {
        return FileRole::compile_c;
    }
    if (ends_with(path, literal(".S"))) {
        return FileRole::compile_asm;
    }
    if (ends_with(path, literal(".hpp")) || ends_with(path, literal(".h"))) {
        FileRole role = header_is_public ? FileRole::public_header : FileRole::private_header;
        return role;
    }
    return FileRole::none;
}

// ============================================================================
// Parsing one manifest.

enum class Keyword : u8 { none, program, module, test, tool, header, source, link, link_word, parent, uses, data, generate };

Keyword keyword_of(Bytes word) {
    if (same(word, literal("program"))) {
        return Keyword::program;
    }
    if (same(word, literal("module"))) {
        return Keyword::module;
    }
    if (same(word, literal("test"))) {
        return Keyword::test;
    }
    if (same(word, literal("tool"))) {
        return Keyword::tool;
    }
    if (same(word, literal("header"))) {
        return Keyword::header;
    }
    if (same(word, literal("source"))) {
        return Keyword::source;
    }
    if (same(word, literal("link"))) {
        return Keyword::link;
    }
    if (same(word, literal("link-word"))) {
        return Keyword::link_word;
    }
    if (same(word, literal("parent"))) {
        return Keyword::parent;
    }
    if (same(word, literal("uses"))) {
        return Keyword::uses;
    }
    if (same(word, literal("data"))) {
        return Keyword::data;
    }
    if (same(word, literal("generate"))) {
        return Keyword::generate;
    }
    return Keyword::none;
}

// Whether a block of `kind` admits a record of `keyword` (section 1).
bool block_admits(BlockKind kind, Keyword keyword) {
    switch (kind) {
    case BlockKind::module:
        return keyword == Keyword::header || keyword == Keyword::source || keyword == Keyword::link ||
               keyword == Keyword::link_word || keyword == Keyword::parent || keyword == Keyword::generate;
    case BlockKind::test:
        return keyword == Keyword::source || keyword == Keyword::uses || keyword == Keyword::data;
    case BlockKind::tool:
        return keyword == Keyword::source || keyword == Keyword::uses;
    }
    return false;
}

// Parses the optional conditions `[when os X] [when arch Y]` that occupy
// words[first, count).
bool parse_conditions(const Bytes* words, u32 first, u32 count, Os& os, Arch& arch) {
    os = Os::any;
    arch = Arch::any;
    u32 at = first;
    if (count - at >= 3 && same(words[at], literal("when")) && same(words[at + 1], literal("os"))) {
        Bytes value = words[at + 2];
        if (same(value, literal("linux"))) {
            os = Os::os_linux;
        } else if (same(value, literal("macos"))) {
            os = Os::os_macos;
        } else if (same(value, literal("windows"))) {
            os = Os::os_windows;
        } else {
            return false;
        }
        at += 3;
    }
    if (count - at >= 3 && same(words[at], literal("when")) && same(words[at + 1], literal("arch"))) {
        Bytes value = words[at + 2];
        if (same(value, literal("x86_64"))) {
            arch = Arch::arch_x86_64;
        } else if (same(value, literal("aarch64"))) {
            arch = Arch::arch_aarch64;
        } else {
            return false;
        }
        at += 3;
    }
    return at == count;
}

struct ParseState {
    State* state;
    Program* program;
    u32 line;
    Bytes text;              // the current line
    bool failed;             // the program has a syntax error
    bool seen_program;
    bool seen_record;
    bool in_block;
    bool block_broken;       // records after a broken opener are skipped
    u32 block;               // current block index
    u32 generates_in_block;
};

void syntax_error(ParseState& parse, Error error) {
    report(*parse.state, (*parse.program).number, parse.line, error, parse.text);
    parse.failed = true;
}

Record new_record(ParseState& parse, RecordKind kind) {
    Record record = {};
    record.kind = kind;
    record.line = parse.line;
    record.block = parse.block;
    record.text = parse.text;
    record.target_block = no_index;
    record.file = no_index;
    return record;
}

void push_record(ParseState& parse, const Record& record) {
    State& state = *parse.state;
    Block& block = state.blocks.data[parse.block];
    if (block.record_count >= record_limit) {
        syntax_error(parse, Error::limit);
        return;
    }
    vec_push(state.records, record);
    block.record_count += 1;
}

void parse_opener(ParseState& parse, BlockKind kind, const Bytes* words, u32 count) {
    State& state = *parse.state;
    Program& program = *parse.program;
    parse.in_block = true;
    parse.block_broken = true;
    if (count != 2) {
        syntax_error(parse, Error::bad_arguments);
        return;
    }
    if (!is_name(words[1])) {
        syntax_error(parse, Error::bad_name);
        return;
    }
    if (program.block_count >= block_limit) {
        syntax_error(parse, Error::limit);
        return;
    }
    u32 index = state.blocks.count;
    u32 existing = 0;
    if (!table_insert(program.blocks, words[1], index, existing)) {
        syntax_error(parse, Error::duplicate_name);
        return;
    }
    Block block = {};
    block.kind = kind;
    block.program = program.number;
    block.name = words[1];
    block.qualified = concatenate(concatenate(program.name, literal(".")), words[1]);
    block.text = parse.text;
    block.line = parse.line;
    block.first_record = state.records.count;
    block.sequence = no_index;
    vec_push(state.blocks, block);
    if (program.block_count == 0) {
        program.first_block = index;
    }
    program.block_count += 1;
    parse.block = index;
    parse.block_broken = false;
    parse.generates_in_block = 0;
}

// A path record of a module, test or tool: header, source, link or data.
void parse_path_record(ParseState& parse, Keyword keyword, const Bytes* words, u32 count) {
    Program& program = *parse.program;
    Os os = Os::any;
    Arch arch = Arch::any;
    bool conditioned = keyword == Keyword::source || keyword == Keyword::link;
    if (count < 2) {
        syntax_error(parse, Error::bad_arguments);
        return;
    }
    if (conditioned) {
        if (!parse_conditions(words, 2, count, os, arch)) {
            syntax_error(parse, Error::bad_arguments);
            return;
        }
    } else if (count != 2) {
        syntax_error(parse, Error::bad_arguments);
        return;
    }
    Bytes path = words[1];
    if (!is_path(path)) {
        syntax_error(parse, Error::bad_path);
        return;
    }
    bool under_include = starts_with(path, literal("include/"));
    Record record = {};
    if (keyword == Keyword::header) {
        record = new_record(parse, RecordKind::header);
        Text interface_prefix = {};
        add(interface_prefix, "include/mir/");
        add(interface_prefix, program.name);
        add(interface_prefix, "/");
        if (!starts_with(path, text_view(interface_prefix))) {
            syntax_error(parse, Error::header_outside_interface);
            return;
        }
        if (!ends_with(path, literal(".hpp")) && !ends_with(path, literal(".h"))) {
            syntax_error(parse, Error::bad_extension);
            return;
        }
        record.role = FileRole::public_header;
    } else {
        if (under_include) {
            syntax_error(parse, Error::source_in_include);
            return;
        }
        if (keyword == Keyword::source) {
            record = new_record(parse, RecordKind::source);
            record.role = role_by_extension(path, false);
            if (record.role == FileRole::none) {
                syntax_error(parse, Error::bad_extension);
                return;
            }
        } else if (keyword == Keyword::link) {
            record = new_record(parse, RecordKind::link);
            if (ends_with(path, literal(".tbd"))) {
                record.role = FileRole::link_tbd;
                if (os != Os::os_macos) {
                    syntax_error(parse, Error::link_without_os);
                    return;
                }
            } else if (ends_with(path, literal(".def"))) {
                record.role = FileRole::link_def;
                if (os != Os::os_windows) {
                    syntax_error(parse, Error::link_without_os);
                    return;
                }
            } else {
                syntax_error(parse, Error::bad_extension);
                return;
            }
        } else {
            record = new_record(parse, RecordKind::data);
            record.role = FileRole::data;
        }
    }
    record.argument = path;
    record.os = os;
    record.arch = arch;
    push_record(parse, record);
}

void parse_link_word(ParseState& parse, const Bytes* words, u32 count) {
    Os os = Os::any;
    Arch arch = Arch::any;
    if (count < 2 || !parse_conditions(words, 2, count, os, arch)) {
        syntax_error(parse, Error::bad_arguments);
        return;
    }
    Record record = new_record(parse, RecordKind::link_word);
    record.argument = words[1];
    record.os = os;
    record.arch = arch;
    push_record(parse, record);
}

void parse_reference_record(ParseState& parse, RecordKind kind, const Bytes* words, u32 count) {
    if (count != 2) {
        syntax_error(parse, Error::bad_arguments);
        return;
    }
    Record record = new_record(parse, kind);
    if (!parse_reference(words[1], record.reference_program, record.reference_name)) {
        syntax_error(parse, Error::bad_name);
        return;
    }
    record.argument = words[1];
    push_record(parse, record);
}

void parse_generate(ParseState& parse, const Bytes* words, u32 count) {
    State& state = *parse.state;
    u32 arrow = 2;
    while (arrow < count && !same(words[arrow], literal("->"))) {
        arrow += 1;
    }
    if (count < 4 || arrow >= count - 1) {
        syntax_error(parse, Error::bad_arguments);
        return;
    }
    Record record = new_record(parse, RecordKind::generate);
    if (!parse_reference(words[1], record.reference_program, record.reference_name)) {
        syntax_error(parse, Error::bad_name);
        return;
    }
    u32 inputs = arrow - 2;
    u32 outputs = count - arrow - 1;
    if (inputs > generate_limit || outputs > generate_limit) {
        syntax_error(parse, Error::limit);
        return;
    }
    for (u32 i = 2; i < arrow; i += 1) {
        if (!is_path(words[i])) {
            syntax_error(parse, Error::bad_path);
            return;
        }
    }
    for (u32 i = arrow + 1; i < count; i += 1) {
        if (!is_file_name(words[i])) {
            syntax_error(parse, Error::bad_path);
            return;
        }
        FileRole role = role_by_extension(words[i], true);
        if (role == FileRole::none) {
            syntax_error(parse, Error::bad_extension);
            return;
        }
    }
    record.argument = words[1];
    record.first_input = state.generate_inputs.count;
    record.input_count = inputs;
    for (u32 i = 2; i < arrow; i += 1) {
        GenerateInput input = {};
        input.path = words[i];
        input.file = no_index;
        vec_push(state.generate_inputs, input);
    }
    record.first_output = state.generate_outputs.count;
    record.output_count = outputs;
    for (u32 i = arrow + 1; i < count; i += 1) {
        GenerateOutput output = {};
        output.name = words[i];
        output.role = role_by_extension(words[i], true);
        vec_push(state.generate_outputs, output);
    }
    parse.generates_in_block += 1;
    record.ordinal = parse.generates_in_block;
    push_record(parse, record);
}

void parse_record_line(ParseState& parse) {
    State& state = *parse.state;
    Program& program = *parse.program;
    Bytes line = parse.text;
    Error bytes_error = check_line_bytes(line, false);
    if (bytes_error != Error::none) {
        syntax_error(parse, bytes_error);
        return;
    }
    bool leading = line.data[0] == ' ';
    bool trailing = line.data[line.count - 1] == ' ';
    bool doubled = false;
    for (usize i = 1; i < line.count; i += 1) {
        if (line.data[i] == ' ' && line.data[i - 1] == ' ') {
            doubled = true;
        }
    }
    if (leading || trailing || doubled) {
        syntax_error(parse, Error::bad_space);
        return;
    }
    u32 count = 0;
    usize start = 0;
    while (start <= line.count) {
        usize end = find_byte(line, ' ', start);
        if (count >= line_limit) {
            trap("parse_record_line: word scratch");
        }
        state.words[count] = slice(line, start, end - start);
        count += 1;
        start = end + 1;
    }
    const Bytes* words = state.words;
    Keyword keyword = keyword_of(words[0]);
    if (keyword == Keyword::none) {
        syntax_error(parse, Error::unknown_keyword);
        return;
    }
    if (keyword == Keyword::program) {
        if (parse.seen_program || parse.seen_record) {
            syntax_error(parse, Error::misplaced_record);
            parse.seen_record = true;
            return;
        }
        parse.seen_program = true;
        parse.seen_record = true;
        if (count != 2) {
            syntax_error(parse, Error::bad_arguments);
            return;
        }
        if (!is_name(words[1])) {
            syntax_error(parse, Error::bad_name);
            return;
        }
        if (!same(words[1], program.name)) {
            syntax_error(parse, Error::program_folder_mismatch);
        }
        return;
    }
    if (!parse.seen_record) {
        parse.seen_record = true;
        syntax_error(parse, Error::missing_program);
    }
    if (keyword == Keyword::module || keyword == Keyword::test || keyword == Keyword::tool) {
        BlockKind kind = BlockKind::tool;
        if (keyword == Keyword::module) {
            kind = BlockKind::module;
        } else if (keyword == Keyword::test) {
            kind = BlockKind::test;
        }
        parse_opener(parse, kind, words, count);
        return;
    }
    if (!parse.in_block) {
        syntax_error(parse, Error::misplaced_record);
        return;
    }
    if (parse.block_broken) {
        return;
    }
    if (!block_admits(state.blocks.data[parse.block].kind, keyword)) {
        syntax_error(parse, Error::misplaced_record);
        return;
    }
    switch (keyword) {
    case Keyword::header:
    case Keyword::source:
    case Keyword::link:
    case Keyword::data:
        parse_path_record(parse, keyword, words, count);
        return;
    case Keyword::link_word:
        parse_link_word(parse, words, count);
        return;
    case Keyword::parent:
        parse_reference_record(parse, RecordKind::parent, words, count);
        return;
    case Keyword::uses:
        parse_reference_record(parse, RecordKind::uses, words, count);
        return;
    case Keyword::generate:
        parse_generate(parse, words, count);
        return;
    case Keyword::none:
    case Keyword::program:
    case Keyword::module:
    case Keyword::test:
    case Keyword::tool:
        break;
    }
    trap("parse_record_line: keyword reached no case");
}

// Parses one manifest's bytes into blocks and records. Sets syntax_valid.
void parse_manifest(State& state, Program& program, Bytes text) {
    ParseState parse = {};
    parse.state = &state;
    parse.program = &program;
    parse.block = no_index;
    if (text.count > manifest_limit) {
        Bytes empty = {};
        report(state, program.number, 0, Error::limit, empty);
        program.syntax_valid = false;
        return;
    }
    usize position = 0;
    if (text.count >= 3 && text.data[0] == 0xef && text.data[1] == 0xbb && text.data[2] == 0xbf) {
        Bytes empty = {};
        report(state, program.number, 1, Error::byte_order_mark, empty);
        parse.failed = true;
        position = 3;
    }
    while (position < text.count) {
        parse.line += 1;
        usize end = find_byte(text, '\n', position);
        bool terminated = end < text.count;
        parse.text = slice(text, position, end - position);
        position = terminated ? end + 1 : text.count;
        if (!terminated) {
            syntax_error(parse, Error::missing_final_lf);
        }
        if (parse.text.count > line_limit) {
            syntax_error(parse, Error::limit);
            continue;
        }
        if (parse.text.count == 0) {
            continue;
        }
        if (parse.text.data[0] == '#') {
            Error comment_error = check_line_bytes(parse.text, true);
            if (comment_error != Error::none) {
                syntax_error(parse, comment_error);
            }
            continue;
        }
        parse_record_line(parse);
    }
    if (!parse.seen_record) {
        Bytes empty = {};
        report(state, program.number, 0, Error::missing_program, empty);
        parse.failed = true;
    }
    program.syntax_valid = !parse.failed;
}

// ============================================================================
// Semantic validation (MANIFEST.md section 3.1).

u64* closure_row(State& state, u32 block) {
    u64* row = state.closures + usize(block) * state.closure_words;
    return row;
}

bool closure_has(State& state, u32 block, u32 position) {
    u64* row = closure_row(state, block);
    bool present = ((row[position >> 6] >> (position & 63)) & 1) != 0;
    return present;
}

void closure_join(State& state, u32 into, u32 from) {
    u64* target = closure_row(state, into);
    u64* source = closure_row(state, from);
    for (u32 w = 0; w < state.closure_words; w += 1) {
        target[w] |= source[w];
    }
}

u32 register_file(State& state, Bytes absolute) {
    u32 existing = 0;
    u32 index = state.files.count;
    if (!table_insert(state.file_index, absolute, index, existing)) {
        return existing;
    }
    FileEntry entry = {};
    entry.path = absolute;
    vec_push(state.files, entry);
    return index;
}

// The 32-byte content digest of a registered file, read once per run.
bool file_digest(State& state, u32 index, const u8*& digest) {
    FileEntry& entry = state.files.data[index];
    if (entry.digested) {
        digest = entry.digest;
        return !entry.unreadable;
    }
    entry.digested = true;
    int descriptor = open(c_string(entry.path), open_read_only | open_close_on_exec);
    if (descriptor < 0) {
        entry.unreadable = true;
        digest = entry.digest;
        return false;
    }
    Blake3 hasher = {};
    blake3_begin(hasher);
    for (;;) {
        long count = read(descriptor, state.read_buffer, read_buffer_bytes);
        if (count < 0) {
            if (last_error() == error_interrupted) {
                continue;
            }
            entry.unreadable = true;
            break;
        }
        if (count == 0) {
            break;
        }
        blake3_update(hasher, state.read_buffer, usize(count));
    }
    close(descriptor);
    blake3_finish(hasher, entry.digest);
    digest = entry.digest;
    return !entry.unreadable;
}

// Checks a declared path on the file system component by component without
// following links.
Error check_program_path(Bytes folder, Bytes path) {
    Text prefix = {};
    add(prefix, folder);
    usize start = 0;
    while (start <= path.count) {
        usize end = find_byte(path, '/', start);
        add(prefix, "/");
        add(prefix, slice(path, start, end - start));
        FileKind kind = file_kind(c_string(text_view(prefix)));
        bool last = end == path.count;
        if (last) {
            if (kind == FileKind::regular) {
                return Error::none;
            }
            Error error = kind == FileKind::missing ? Error::path_missing : Error::path_not_regular;
            return error;
        }
        if (kind == FileKind::symlink) {
            return Error::path_through_link;
        }
        if (kind != FileKind::directory) {
            return Error::path_missing;
        }
        start = end + 1;
    }
    return Error::path_missing;
}

// The include names of one program, for collision checks: exact name and
// whether it came from a generate record.
struct IncludeName {
    Bytes name;
    bool generated;
};

struct ProgramChecks {
    NameTable paths;          // exact declared path
    NameTable folded_paths;   // ASCII-folded declared path
    NameTable outputs;        // generate output names
    NameTable folded_includes;
    Vec<IncludeName> includes;
};

void semantic_error(State& state, const Record& record, Error error) {
    report(state, state.blocks.data[record.block].program, record.line, error, record.text);
}

bool check_declared_path(State& state, Program& program, ProgramChecks& checks, Record& record) {
    Error error = check_program_path(program.folder, record.argument);
    if (error != Error::none) {
        semantic_error(state, record, error);
        return false;
    }
    u32 existing = 0;
    if (!table_insert(checks.paths, record.argument, 0, existing)) {
        semantic_error(state, record, Error::path_duplicate);
        return false;
    }
    if (!table_insert(checks.folded_paths, ascii_folded(record.argument), 0, existing)) {
        semantic_error(state, record, Error::path_case_collision);
        return false;
    }
    record.file = register_file(state, join_path(program.folder, record.argument));
    return true;
}

// Records an include name; reports a generated name that collides with any
// other, exactly (include-name-collision) or by case (path-case-collision).
void check_include_name(State& state, ProgramChecks& checks, const Record& record, Bytes name, bool generated) {
    IncludeName entry = {};
    entry.name = name;
    entry.generated = generated;
    u32 index = checks.includes.count;
    u32 existing = 0;
    if (table_insert(checks.folded_includes, ascii_folded(name), index, existing)) {
        vec_push(checks.includes, entry);
        return;
    }
    const IncludeName& other = checks.includes.data[existing];
    if (!generated && !other.generated) {
        return;  // two declared headers: the path checks report them
    }
    Error error = same(other.name, name) ? Error::include_name_collision : Error::path_case_collision;
    semantic_error(state, record, error);
}

// Resolves a parent, uses or generate reference of block `user`.
bool resolve_reference(State& state, Program& program, u32 user, Record& record, BlockKind wanted) {
    u32 target = no_index;
    Error wrong_kind = wanted == BlockKind::tool ? Error::not_a_tool : Error::not_a_module;
    if (record.reference_program.count > 0) {
        if (same(record.reference_program, program.name)) {
            semantic_error(state, record, Error::qualified_own_program);
            return false;
        }
        u32 other = program_number(record.reference_program);
        if (other == 0) {
            semantic_error(state, record, Error::unknown_program);
            return false;
        }
        if (!admits_parent(program.number, other)) {
            semantic_error(state, record, Error::program_not_parent);
            return false;
        }
        Program& parent = state.programs[other];
        if (!parent.valid) {
            semantic_error(state, record, Error::parent_program_invalid);
            return false;
        }
        if (!table_find(parent.blocks, record.reference_name, target)) {
            semantic_error(state, record, Error::unknown_block);
            return false;
        }
    } else {
        if (!table_find(program.blocks, record.reference_name, target)) {
            semantic_error(state, record, Error::unknown_block);
            return false;
        }
        if (target == user && record.kind == RecordKind::parent) {
            semantic_error(state, record, Error::self_parent);
            return false;
        }
    }
    const Block& found = state.blocks.data[target];
    if (found.kind != wanted) {
        semantic_error(state, record, wrong_kind);
        return false;
    }
    if (found.program == program.number && target >= user) {
        semantic_error(state, record, Error::declared_later);
        return false;
    }
    if (found.sequence >= state.blocks.data[user].sequence) {
        semantic_error(state, record, Error::cycle);
        return false;
    }
    const Block& owner = state.blocks.data[user];
    for (u32 r = owner.first_record; r < owner.first_record + owner.record_count; r += 1) {
        const Record& earlier = state.records.data[r];
        if (&earlier == &record) {
            break;
        }
        if (earlier.kind == record.kind && earlier.target_block == target) {
            semantic_error(state, record, Error::duplicate_reference);
            return false;
        }
    }
    record.target_block = target;
    return true;
}

bool tool_builds_for_host(State& state, u32 tool) {
    const Block& block = state.blocks.data[tool];
    for (u32 r = block.first_record; r < block.first_record + block.record_count; r += 1) {
        const Record& record = state.records.data[r];
        if (record.kind == RecordKind::source && is_compiled(record.role) &&
            condition_applies(record.os, record.arch, host_target)) {
            return true;
        }
    }
    return false;
}

void check_generate(State& state, Program& program, ProgramChecks& checks, u32 module, Record& record) {
    if (resolve_reference(state, program, module, record, BlockKind::tool)) {
        u32 tool = record.target_block;
        if (!tool_builds_for_host(state, tool)) {
            semantic_error(state, record, Error::tool_not_host_buildable);
        }
        u32 limit = state.blocks.data[module].sequence;
        for (u32 position = limit; position < state.sequence.count; position += 1) {
            if (closure_has(state, tool, position)) {
                semantic_error(state, record, Error::tool_depends_on_user);
                break;
            }
        }
    }
    for (u32 i = 0; i < record.input_count; i += 1) {
        GenerateInput& input = state.generate_inputs.data[record.first_input + i];
        Error error = check_program_path(program.folder, input.path);
        if (error != Error::none) {
            semantic_error(state, record, error);
            continue;
        }
        for (u32 j = 0; j < i; j += 1) {
            if (same(state.generate_inputs.data[record.first_input + j].path, input.path)) {
                semantic_error(state, record, Error::path_duplicate);
            }
        }
        input.file = register_file(state, join_path(program.folder, input.path));
    }
    for (u32 i = 0; i < record.output_count; i += 1) {
        const GenerateOutput& output = state.generate_outputs.data[record.first_output + i];
        u32 existing = 0;
        if (!table_insert(checks.outputs, output.name, 0, existing)) {
            semantic_error(state, record, Error::duplicate_output);
            continue;
        }
        if (output.role == FileRole::public_header) {
            Text name = {};
            add(name, "mir/");
            add(name, program.name);
            add(name, "/");
            add(name, output.name);
            check_include_name(state, checks, record, finish(name), true);
        }
    }
}

void validate_program(State& state, Program& program) {
    u32 before = diagnostic_total(state);
    ProgramChecks checks = {};
    for (u32 b = program.first_block; b < program.first_block + program.block_count; b += 1) {
        Block& block = state.blocks.data[b];
        u32 headers = 0;
        u32 sources = 0;
        u32 generates = 0;
        u32 uses = 0;
        for (u32 r = block.first_record; r < block.first_record + block.record_count; r += 1) {
            Record& record = state.records.data[r];
            switch (record.kind) {
            case RecordKind::header:
                headers += 1;
                if (check_declared_path(state, program, checks, record)) {
                    check_include_name(state, checks, record, drop_front(record.argument, 8), false);
                }
                break;
            case RecordKind::source:
                sources += 1;
                check_declared_path(state, program, checks, record);
                break;
            case RecordKind::link:
            case RecordKind::data:
                check_declared_path(state, program, checks, record);
                break;
            case RecordKind::link_word:
                break;
            case RecordKind::parent:
                resolve_reference(state, program, b, record, BlockKind::module);
                break;
            case RecordKind::uses:
                uses += 1;
                resolve_reference(state, program, b, record, BlockKind::module);
                break;
            case RecordKind::generate:
                generates += 1;
                check_generate(state, program, checks, b, record);
                break;
            }
        }
        bool empty = false;
        if (block.kind == BlockKind::module) {
            empty = headers + sources + generates == 0;
        } else if (block.kind == BlockKind::test) {
            empty = sources == 0 || uses == 0;
        } else {
            empty = sources == 0;
        }
        if (empty) {
            report(state, program.number, block.line, Error::empty_block, block.text);
        }
        // the closure: a module and its transitive parents; a test or tool,
        // the union of the closures of what it uses
        u64* row = closure_row(state, b);
        if (block.kind == BlockKind::module) {
            row[block.sequence >> 6] |= u64(1) << (block.sequence & 63);
        }
        for (u32 r = block.first_record; r < block.first_record + block.record_count; r += 1) {
            const Record& record = state.records.data[r];
            bool joins = record.kind == RecordKind::parent || record.kind == RecordKind::uses;
            if (joins && record.target_block != no_index) {
                closure_join(state, b, record.target_block);
            }
        }
    }
    program.valid = diagnostic_total(state) == before;
}

// ============================================================================
// Loading and validating every manifest a request reaches.

void load_program(State& state, u32 number, u32* worklist, u32& worklist_count) {
    Program& program = state.programs[number];
    Bytes manifest = join_path(program.folder, literal("mir.manifest"));
    FileKind kind = file_kind_of(manifest);
    Bytes empty = {};
    if (kind != FileKind::regular) {
        report(state, number, 0, Error::manifest_missing, empty);
        return;
    }
    Bytes text = {};
    ReadResult result = read_file(manifest, manifest_limit, text);
    if (result == ReadResult::too_large) {
        report(state, number, 0, Error::limit, empty);
        return;
    }
    if (result != ReadResult::ok) {
        report(state, number, 0, Error::manifest_missing, empty);
        return;
    }
    program.loaded = true;
    parse_manifest(state, program, text);
    if (!program.syntax_valid) {
        return;
    }
    for (u32 b = program.first_block; b < program.first_block + program.block_count; b += 1) {
        const Block& block = state.blocks.data[b];
        for (u32 r = block.first_record; r < block.first_record + block.record_count; r += 1) {
            const Record& record = state.records.data[r];
            if (record.reference_program.count == 0) {
                continue;
            }
            u32 other = program_number(record.reference_program);
            if (other == 0 || other == number || !admits_parent(number, other)) {
                continue;
            }
            if (!state.programs[other].reached) {
                state.programs[other].reached = true;
                worklist[worklist_count] = other;
                worklist_count += 1;
            }
        }
    }
}

void prepare_programs(State& state) {
    for (u32 n = 1; n <= program_count; n += 1) {
        Program& program = state.programs[n];
        program.number = n;
        program.name = from_c(program_rows[n - 1].name);
        Text folder = {};
        add(folder, state.root);
        add(folder, "/mir/");
        add(folder, program.name);
        program.folder = finish(folder);
        Text manifest = {};
        add(manifest, "mir/");
        add(manifest, program.name);
        add(manifest, "/mir.manifest");
        program.manifest_name = finish(manifest);
    }
}

// Reads every manifest reached from the requested programs, assigns the
// global module sequence, validates in plan order. Returns false when any
// error was reported.
bool load_and_validate(State& state) {
    u32 worklist[program_count + 1] = {};
    u32 worklist_count = 0;
    for (u32 n = 1; n <= program_count; n += 1) {
        if (state.programs[n].reached) {
            worklist[worklist_count] = n;
            worklist_count += 1;
        }
    }
    u32 next = 0;
    while (next < worklist_count) {
        load_program(state, worklist[next], worklist, worklist_count);
        next += 1;
    }
    // the global sequence: programs by number, blocks in declaration order
    for (u32 n = 1; n <= program_count; n += 1) {
        Program& program = state.programs[n];
        if (!program.loaded || !program.syntax_valid) {
            continue;
        }
        for (u32 b = program.first_block; b < program.first_block + program.block_count; b += 1) {
            state.blocks.data[b].sequence = state.sequence.count;
            vec_push(state.sequence, b);
        }
    }
    state.closure_words = (state.sequence.count + 63) / 64;
    if (state.closure_words == 0) {
        state.closure_words = 1;
    }
    state.closures = take_array<u64>(usize(state.blocks.count + 1) * state.closure_words);
    for (u32 n = 1; n <= program_count; n += 1) {
        Program& program = state.programs[n];
        if (program.loaded && program.syntax_valid) {
            validate_program(state, program);
        }
    }
    return diagnostic_total(state) == 0;
}

// ============================================================================
// seed.lock: the compile, link and link-sanitize words of each target, and
// the identity.

void split_words(Bytes line, Vec<Bytes>& words) {
    usize start = 0;
    while (start < line.count) {
        usize end = find_byte(line, ' ', start);
        if (end > start) {
            vec_push(words, slice(line, start, end - start));
        }
        start = end + 1;
    }
}

bool read_seed_lock(State& state) {
    Bytes path = join_path(state.root, literal("mir/boot/seed.lock"));
    Bytes text = {};
    ReadResult result = read_file(path, usize(1) << 30, text);
    if (result != ReadResult::ok) {
        Text message = {};
        add(message, "seedbuild: cannot read ");
        add(message, path);
        add(message, "\n");
        emit_error(text_view(message));
        return false;
    }
    usize position = 0;
    while (position < text.count) {
        usize end = find_byte(text, '\n', position);
        Bytes line = slice(text, position, end - position);
        position = end + 1;
        if (starts_with(line, literal("identity "))) {
            state.lock.identity = drop_front(line, 9);
            continue;
        }
        bool compile = starts_with(line, literal("compile "));
        bool link = starts_with(line, literal("link "));
        bool link_sanitize = starts_with(line, literal("link-sanitize "));
        if (!compile && !link && !link_sanitize) {
            continue;
        }
        Vec<Bytes> words = {};
        split_words(line, words);
        if (words.count < 2) {
            continue;
        }
        // "link <path> <target>" records of symbolic links share the word
        // `link`; only a second word naming a target makes link words.
        u32 target = target_number(words.data[1]);
        if (target == no_index) {
            continue;
        }
        TargetWords& entry = state.lock.targets[target];
        Vec<Bytes>* into = &entry.link;
        if (compile) {
            into = &entry.compile;
            entry.has_compile = true;
        } else if (link_sanitize) {
            into = &entry.link_sanitize;
            entry.has_link_sanitize = true;
        } else {
            entry.has_link = true;
        }
        for (u32 i = 2; i < words.count; i += 1) {
            Bytes word = words.data[i];
            vec_push(*into, word);
            if (compile && starts_with(word, literal("-resource-dir="))) {
                entry.resource_share = concatenate(drop_front(word, 14), literal("/share/"));
            }
            if (compile && starts_with(word, literal("--sysroot="))) {
                entry.sysroot = drop_front(word, 10);
            }
        }
    }
    if (state.lock.identity.count != 64) {
        Text message = {};
        add(message, "seedbuild: ");
        add(message, path);
        add(message, " has no identity record\n");
        emit_error(text_view(message));
        return false;
    }
    return true;
}

// ============================================================================
// Child processes. Each job runs with its standard input from /dev/null and
// its standard output and standard error captured to one pipe; the pool
// drains every pipe by poll and replays nothing itself.

char** c_vector(const Vec<Bytes>& words) {
    char** vector = take_array<char*>(usize(words.count) + 1);
    for (u32 i = 0; i < words.count; i += 1) {
        vector[i] = c_string(words.data[i]);
    }
    vector[words.count] = nullptr;
    return vector;
}

// A job running `program` with `words` as its arguments after the program
// itself, in `directory`, with PATH=/usr/bin:/bin and `environment` as its
// whole environment.
Job make_job(Bytes program, const Vec<Bytes>& words, Bytes directory, const Vec<Bytes>& environment) {
    Job job = {};
    Vec<Bytes> arguments = {};
    vec_push(arguments, program);
    for (u32 i = 0; i < words.count; i += 1) {
        vec_push(arguments, words.data[i]);
    }
    Vec<Bytes> variables = {};
    vec_push(variables, literal("PATH=/usr/bin:/bin"));
    for (u32 i = 0; i < environment.count; i += 1) {
        vec_push(variables, environment.data[i]);
    }
    job.program = c_string(program);
    job.arguments = c_vector(arguments);
    job.environment = c_vector(variables);
    job.directory = c_string(directory);
    Text command = {};
    add(command, "cd ");
    add(command, directory);
    add(command, " &&");
    for (u32 i = 0; i < arguments.count; i += 1) {
        add(command, " ");
        add(command, arguments.data[i]);
    }
    job.command = finish(command);
    job.descriptor = -1;
    return job;
}

void job_start(Job& job) {
    int pipe_ends[2] = {-1, -1};
    if (pipe2(pipe_ends, open_close_on_exec) != 0) {
        job.start_error = last_error();
        return;
    }
    SpawnFileActions actions = {};
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", open_read_only, 0);
    posix_spawn_file_actions_adddup2(&actions, pipe_ends[1], 1);
    posix_spawn_file_actions_adddup2(&actions, pipe_ends[1], 2);
    posix_spawn_file_actions_addchdir_np(&actions, job.directory);
    int pid = 0;
    int result = posix_spawn(&pid, job.program, &actions, nullptr, job.arguments, job.environment);
    posix_spawn_file_actions_destroy(&actions);
    close(pipe_ends[1]);
    if (result != 0) {
        close(pipe_ends[0]);
        job.start_error = result;
        return;
    }
    job.started = true;
    job.pid = pid;
    job.descriptor = pipe_ends[0];
}

void job_wait(Job& job) {
    int status = 0;
    for (;;) {
        int result = waitpid(job.pid, &status, 0);
        if (result >= 0) {
            break;
        }
        if (last_error() != error_interrupted) {
            status = 0x7f;  // not an exit: reported as a failure
            break;
        }
    }
    job.status = status;
}

bool job_succeeded(const Job& job) {
    bool exited = (job.status & 0x7f) == 0;
    bool zero = ((job.status >> 8) & 0xff) == 0;
    return job.started && exited && zero;
}

void job_append(Job& job, const u8* bytes, usize count) {
    if (usize(job.output.count) + count > job_output_limit) {
        job.output_truncated = true;
        return;
    }
    Text text = {};
    text.bytes = job.output;
    Bytes part = {};
    part.data = bytes;
    part.count = count;
    add(text, part);
    job.output = text.bytes;
}

// Runs jobs[first, first + count) with at most `width` alive at once.
void run_jobs(State& state, Vec<Job>& jobs, u32 first, u32 count, u32 width) {
    if (count == 0) {
        return;
    }
    u32 slots = width < count ? width : count;
    PollRecord* records = take_array<PollRecord>(slots);
    u32* slot_job = take_array<u32>(slots);
    u32 next = first;
    u32 end = first + count;
    u32 running = 0;
    while (next < end || running > 0) {
        while (running < slots && next < end) {
            Job& job = jobs.data[next];
            job_start(job);
            if (job.started) {
                records[running].descriptor = job.descriptor;
                records[running].events = poll_in;
                records[running].returned_events = 0;
                slot_job[running] = next;
                running += 1;
            }
            next += 1;
        }
        if (running == 0) {
            continue;
        }
        int ready = poll(records, running, -1);
        if (ready < 0) {
            if (last_error() == error_interrupted) {
                continue;
            }
            trap("run_jobs: poll failed");
        }
        u32 slot = 0;
        while (slot < running) {
            short events = records[slot].returned_events;
            records[slot].returned_events = 0;
            if ((events & (poll_in | poll_hang_up | poll_error)) == 0) {
                slot += 1;
                continue;
            }
            Job& job = jobs.data[slot_job[slot]];
            long got = read(job.descriptor, state.read_buffer, read_buffer_bytes);
            if (got > 0) {
                job_append(job, state.read_buffer, usize(got));
                slot += 1;
                continue;
            }
            if (got < 0 && last_error() == error_interrupted) {
                slot += 1;
                continue;
            }
            close(job.descriptor);
            job.descriptor = -1;
            job_wait(job);
            running -= 1;
            records[slot] = records[running];
            slot_job[slot] = slot_job[running];
        }
    }
}

bool run_one(State& state, Job& job) {
    Vec<Job> jobs = {};
    vec_push(jobs, job);
    run_jobs(state, jobs, 0, 1, 1);
    job = jobs.data[0];
    bool succeeded = job_succeeded(job);
    return succeeded;
}

Bytes job_output(const Job& job) {
    Bytes output = {};
    output.data = job.output.data;
    output.count = job.output.count;
    return output;
}

// The report of a failed job: the command, how it ended, its output.
void report_job(const Job& job) {
    Text text = {};
    add(text, "  $ ");
    add(text, job.command);
    add(text, "\n");
    if (!job.started) {
        add(text, "  cannot start: error ");
        add_decimal(text, u64(job.start_error));
        add(text, "\n");
    } else if ((job.status & 0x7f) != 0) {
        add(text, "  ended by signal ");
        add_decimal(text, u64(job.status & 0x7f));
        add(text, "\n");
    } else if (((job.status >> 8) & 0xff) != 0) {
        add(text, "  exit status ");
        add_decimal(text, u64((job.status >> 8) & 0xff));
        add(text, "\n");
    }
    emit_text(text);
    Bytes output = job_output(job);
    emit(output);
    if (output.count > 0 && output.data[output.count - 1] != '\n') {
        emit(literal("\n"));
    }
    if (job.output_truncated) {
        emit(literal("  (output truncated)\n"));
    }
}

void report_line(Error error, Bytes subject, Bytes detail) {
    Text text = {};
    add(text, error_name(error));
    add(text, " ");
    add(text, subject);
    if (detail.count > 0) {
        add(text, " ");
        add(text, detail);
    }
    add(text, "\n");
    emit_text(text);
}

// ============================================================================
// Output trees.

Tree& tree_for(State& state, u32 target, bool sanitize) {
    u32 slot = target * 2 + (sanitize ? 1 : 0);
    if (state.trees[slot] != nullptr) {
        return *state.trees[slot];
    }
    Tree* tree = take_one<Tree>();
    usize count = usize(state.blocks.count) + 1;
    (*tree).target = target;
    (*tree).sanitize = sanitize;
    Text name = {};
    add(name, from_c(target_rows[target].name));
    if (sanitize) {
        add(name, "-sanitize");
    }
    (*tree).name = finish(name);
    (*tree).directory = join_path(state.out, (*tree).name);
    (*tree).prepared = take_array<bool>(count);
    (*tree).prepare_failed = take_array<bool>(count);
    (*tree).item_first = take_array<u32>(count);
    (*tree).item_count = take_array<u32>(count);
    (*tree).view_names = take_array<NameTable>(count);
    (*tree).archive = take_array<Stage>(count);
    (*tree).image = take_array<Stage>(count);
    (*tree).image_relative = take_array<Bytes>(count);
    (*tree).generated_placed = take_array<bool>(count);
    state.trees[slot] = tree;
    return *tree;
}

Bytes seed_tool(State& state, const char* name) {
    Bytes path = join_path(join_path(state.seed, literal("bin")), from_c(name));
    return path;
}

Bytes store_object(State& state, const u8* key) {
    Text text = {};
    add(text, state.out);
    add(text, "/store/");
    add_hex(text, key, 16);
    add(text, ".o");
    Bytes path = finish(text);
    return path;
}

Bytes view_directory(const Tree& tree, const Block& block) {
    Text text = {};
    add(text, tree.directory);
    add(text, "/view/");
    add(text, block.qualified);
    Bytes path = finish(text);
    return path;
}

Bytes generated_path(const Tree& tree, const Block& module, Bytes name) {
    Text text = {};
    add(text, tree.directory);
    add(text, "/gen/");
    add(text, module.qualified);
    add(text, "/");
    add(text, name);
    Bytes path = finish(text);
    return path;
}

Bytes generate_store_directory(State& state, const Record& record) {
    Text text = {};
    add(text, state.out);
    add(text, "/store/");
    add_hex(text, record.generate_key, 16);
    Bytes path = finish(text);
    return path;
}

void push_words(Vec<Bytes>& words, const char* const* list, u32 count) {
    for (u32 i = 0; i < count; i += 1) {
        vec_push(words, from_c(list[i]));
    }
}

// The compile words for one source after the program (section 3.3). A .S
// file takes no optimization level, -g, -ffile-compilation-dir or dialect
// word: under -Werror any of them may count as unused while assembling.
void compile_words(State& state, const Tree& tree, FileRole role, Bytes name, Vec<Bytes>& words) {
    const TargetWords& target = state.lock.targets[tree.target];
    for (u32 i = 0; i < target.compile.count; i += 1) {
        vec_push(words, target.compile.data[i]);
    }
    const char* const cpp_words[12] = {"-std=c++20", "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics",
                                       "-nostdinc", "-nostdinc++", "-ffp-contract=off", "-fno-fast-math",
                                       "-fvisibility=hidden", "-Wall", "-Wextra", "-Werror"};
    const char* const c_words[8] = {"-std=c11", "-nostdinc", "-ffp-contract=off", "-fno-fast-math",
                                    "-fvisibility=hidden", "-Wall", "-Wextra", "-Werror"};
    const char* const asm_words[4] = {"-nostdinc", "-Wall", "-Wextra", "-Werror"};
    const char* const ordinary_level[1] = {"-O2"};
    const char* const sanitize_level[2] = {"-O1", "-g"};
    const char* const sanitize_words[3] = {"-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                                           "-DMIR_SANITIZE=1"};
    if (role == FileRole::compile_asm) {
        push_words(words, asm_words, 4);
        if (tree.sanitize) {
            vec_push(words, literal("-DMIR_SANITIZE=1"));
        }
    } else {
        if (role == FileRole::compile_cpp) {
            push_words(words, cpp_words, 12);
        } else {
            push_words(words, c_words, 8);
        }
        if (tree.sanitize) {
            push_words(words, sanitize_level, 2);
        } else {
            push_words(words, ordinary_level, 1);
        }
        vec_push(words, literal("-ffile-compilation-dir=/mir"));
        if (tree.sanitize) {
            push_words(words, sanitize_words, 3);
        }
    }
    vec_push(words, literal("-I"));
    vec_push(words, literal("include"));
    vec_push(words, literal("-MD"));
    vec_push(words, literal("-MF"));
    vec_push(words, concatenate(concatenate(literal("obj/"), name), literal(".d")));
    vec_push(words, literal("-c"));
    vec_push(words, name);
    vec_push(words, literal("-o"));
    vec_push(words, concatenate(concatenate(literal("obj/"), name), literal(".o")));
}

const char* compiler_for(FileRole role) {
    const char* name = role == FileRole::compile_cpp ? "clang++" : "clang";
    return name;
}

// ============================================================================
// Views (section 3.2).

struct ViewBuilder {
    Bytes directory;
    NameTable* names;
    NameTable made_directories;
    Vec<ViewEntry> entries;
    bool failed;
};

void view_add(ViewBuilder& view, Bytes name, Bytes target, u32 file) {
    Bytes link_path = join_path(view.directory, name);
    Bytes parent = directory_part(link_path);
    u32 existing = 0;
    if (table_insert(view.made_directories, parent, 0, existing)) {
        if (!make_directories(parent)) {
            view.failed = true;
            return;
        }
    }
    if (!make_link(target, link_path)) {
        view.failed = true;
        return;
    }
    table_insert(*view.names, name, 0, existing);
    ViewEntry entry = {};
    entry.name = name;
    entry.file = file;
    vec_push(view.entries, entry);
}

// Links a module's generated outputs into the tree's gen folder from the
// store; its generate records are complete.
bool place_generated(State& state, Tree& tree, u32 module) {
    if (tree.generated_placed[module]) {
        return true;
    }
    tree.generated_placed[module] = true;
    const Block& block = state.blocks.data[module];
    bool any = false;
    for (u32 r = block.first_record; r < block.first_record + block.record_count; r += 1) {
        if (state.records.data[r].kind == RecordKind::generate) {
            any = true;
        }
    }
    if (!any) {
        return true;
    }
    Text folder_text = {};
    add(folder_text, tree.directory);
    add(folder_text, "/gen/");
    add(folder_text, block.qualified);
    Bytes folder = finish(folder_text);
    if (!remove_tree(folder) || !make_directories(folder)) {
        return false;
    }
    for (u32 r = block.first_record; r < block.first_record + block.record_count; r += 1) {
        const Record& record = state.records.data[r];
        if (record.kind != RecordKind::generate) {
            continue;
        }
        if (record.generate_stage != Stage::ready) {
            trap("place_generated: generate step not complete");
        }
        Bytes stored = generate_store_directory(state, record);
        for (u32 o = 0; o < record.output_count; o += 1) {
            Bytes name = state.generate_outputs.data[record.first_output + o].name;
            if (!make_link(join_path(stored, name), join_path(folder, name))) {
                return false;
            }
        }
    }
    return true;
}

// Builds a block's view in a tree, lists its compile items and computes
// their keys. Runs once per block and tree.
bool prepare_block(State& state, Tree& tree, u32 index) {
    if (tree.prepared[index]) {
        return !tree.prepare_failed[index];
    }
    tree.prepared[index] = true;
    tree.prepare_failed[index] = true;
    tree.item_first[index] = tree.items.count;
    const Block& block = state.blocks.data[index];
    const Program& program = state.programs[block.program];
    ViewBuilder view = {};
    view.directory = view_directory(tree, block);
    view.names = &tree.view_names[index];
    if (!remove_tree(view.directory) || !make_directories(view.directory)) {
        report_line(Error::compile_failed, block.qualified, literal("(the view cannot be made)"));
        return false;
    }
    // the include view: every module of the closure, in sequence order
    for (u32 position = 0; position < state.sequence.count; position += 1) {
        if (!closure_has(state, index, position)) {
            continue;
        }
        u32 module = state.sequence.data[position];
        const Block& member = state.blocks.data[module];
        const Program& owner = state.programs[member.program];
        if (!place_generated(state, tree, module)) {
            view.failed = true;
        }
        for (u32 r = member.first_record; r < member.first_record + member.record_count; r += 1) {
            const Record& record = state.records.data[r];
            if (record.kind == RecordKind::header) {
                Bytes name = concatenate(literal("include/"), drop_front(record.argument, 8));
                view_add(view, name, state.files.data[record.file].path, record.file);
            } else if (record.kind == RecordKind::generate) {
                for (u32 o = 0; o < record.output_count; o += 1) {
                    const GenerateOutput& output = state.generate_outputs.data[record.first_output + o];
                    if (output.role != FileRole::public_header) {
                        continue;
                    }
                    Text name = {};
                    add(name, "include/mir/");
                    add(name, owner.name);
                    add(name, "/");
                    add(name, output.name);
                    Bytes target = generated_path(tree, member, output.name);
                    view_add(view, finish(name), target, register_file(state, target));
                }
            }
        }
    }
    // the block's own sources, generated sources at their generate's place
    for (u32 r = block.first_record; r < block.first_record + block.record_count; r += 1) {
        const Record& record = state.records.data[r];
        if (record.kind == RecordKind::source) {
            if (!condition_applies(record.os, record.arch, tree.target)) {
                continue;
            }
            Bytes name = join_path(program.name, record.argument);
            view_add(view, name, state.files.data[record.file].path, record.file);
            if (is_compiled(record.role)) {
                Item item = {};
                item.block = index;
                item.name = name;
                item.role = record.role;
                vec_push(tree.items, item);
            }
        } else if (record.kind == RecordKind::generate) {
            for (u32 o = 0; o < record.output_count; o += 1) {
                const GenerateOutput& output = state.generate_outputs.data[record.first_output + o];
                if (!is_compiled(output.role)) {
                    continue;
                }
                Bytes name = concatenate(literal("gen/"), output.name);
                Bytes target = generated_path(tree, block, output.name);
                view_add(view, name, target, register_file(state, target));
                Item item = {};
                item.block = index;
                item.name = name;
                item.role = output.role;
                vec_push(tree.items, item);
            }
        }
    }
    tree.item_count[index] = tree.items.count - tree.item_first[index];
    // object folders
    Bytes objects = join_path(view.directory, literal("obj"));
    for (u32 i = tree.item_first[index]; i < tree.items.count; i += 1) {
        Bytes object_folder = directory_part(join_path(objects, tree.items.data[i].name));
        if (!make_directories(object_folder)) {
            view.failed = true;
        }
    }
    // the view digest: every entry's name and content digest, in view order
    Blake3 view_hasher = {};
    blake3_begin(view_hasher);
    hash_field(view_hasher, literal("seedbuild-view-1"));
    for (u32 e = 0; e < view.entries.count; e += 1) {
        const ViewEntry& entry = view.entries.data[e];
        const u8* digest = nullptr;
        if (!file_digest(state, entry.file, digest)) {
            report_line(Error::compile_failed, block.qualified, state.files.data[entry.file].path);
            view.failed = true;
            continue;
        }
        hash_field(view_hasher, entry.name);
        blake3_update(view_hasher, digest, 32);
    }
    u8 view_digest[32] = {};
    blake3_finish(view_hasher, view_digest);
    if (view.failed) {
        for (u32 i = tree.item_first[index]; i < tree.items.count; i += 1) {
            tree.items.data[i].stage = Stage::failed;
        }
        report_line(Error::compile_failed, block.qualified, literal("(the view is incomplete)"));
        return false;
    }
    // object keys
    for (u32 i = tree.item_first[index]; i < tree.items.count; i += 1) {
        Item& item = tree.items.data[i];
        Vec<Bytes> words = {};
        compile_words(state, tree, item.role, item.name, words);
        Blake3 hasher = {};
        blake3_begin(hasher);
        hash_field(hasher, literal("seedbuild-object-1"));
        hash_field(hasher, state.lock.identity);
        hash_field(hasher, from_c(compiler_for(item.role)));
        for (u32 w = 0; w < words.count; w += 1) {
            hash_field(hasher, words.data[w]);
        }
        blake3_update(hasher, view_digest, 32);
        u8 full[32] = {};
        blake3_finish(hasher, full);
        __builtin_memcpy(item.key, full, 16);
    }
    tree.prepare_failed[index] = false;
    return true;
}

// ============================================================================
// Dependency check (section 3.2): every file a compile read is an entry of
// its view, or a file of the seed's resource share directory.

bool dependency_inside(State& state, const Tree& tree, u32 index, Bytes view, Bytes dependency) {
    const TargetWords& target = state.lock.targets[tree.target];
    if (target.resource_share.count > 0 && starts_with(dependency, target.resource_share)) {
        return true;
    }
    Bytes relative = dependency;
    if (dependency.count > 0 && dependency.data[0] == '/') {
        Bytes prefix = concatenate(view, literal("/"));
        if (!starts_with(dependency, prefix)) {
            return false;
        }
        relative = drop_front(dependency, prefix.count);
    }
    Bytes normal = {};
    if (!normalize_lexical(relative, normal)) {
        return false;
    }
    u32 value = 0;
    bool found = table_find(tree.view_names[index], normal, value);
    return found;
}

// Parses a make-format dependency file; returns false with the first
// dependency outside the view in `outside`.
bool check_dependencies(State& state, const Tree& tree, u32 index, Bytes view, Bytes text, Bytes& outside) {
    Bytes empty = {};
    outside = empty;
    usize position = 0;
    // skip the target: up to the first ':' followed by white space or the end
    while (position < text.count) {
        if (text.data[position] == ':') {
            bool at_end = position + 1 == text.count;
            u8 after = at_end ? u8(' ') : text.data[position + 1];
            if (after == ' ' || after == '\n' || after == '\t' || after == '\r') {
                position += 1;
                break;
            }
        }
        position += 1;
    }
    Text token = {};
    bool in_token = false;
    while (position <= text.count) {
        bool at_end = position == text.count;
        u8 value = at_end ? u8('\n') : text.data[position];
        if (!at_end && value == '\\' && position + 1 < text.count) {
            u8 next = text.data[position + 1];
            if (next == '\n') {
                position += 2;
                value = ' ';
            } else if (next == '\r' && position + 2 < text.count && text.data[position + 2] == '\n') {
                position += 3;
                value = ' ';
            } else {
                add_byte(token, next);
                in_token = true;
                position += 2;
                continue;
            }
        } else if (!at_end && value == '$' && position + 1 < text.count && text.data[position + 1] == '$') {
            add_byte(token, '$');
            in_token = true;
            position += 2;
            continue;
        } else {
            position += 1;
        }
        bool separator = value == ' ' || value == '\n' || value == '\t' || value == '\r';
        if (separator) {
            if (in_token) {
                Bytes dependency = finish(token);
                if (!dependency_inside(state, tree, index, view, dependency)) {
                    outside = dependency;
                    return false;
                }
                token.bytes.count = 0;
                in_token = false;
            }
            if (at_end) {
                break;
            }
            continue;
        }
        add_byte(token, value);
        in_token = true;
    }
    return true;
}

// ============================================================================
// Compiles.

void fail_item(Tree& tree, Item& item) {
    item.stage = Stage::failed;
    tree.failed += 1;
}

void finish_compile(State& state, Tree& tree, Item& item, const Job& job) {
    const Block& block = state.blocks.data[item.block];
    Bytes view = view_directory(tree, block);
    if (!job_succeeded(job)) {
        report_line(Error::compile_failed, block.qualified, item.name);
        report_job(job);
        fail_item(tree, item);
        return;
    }
    Bytes object = join_path(view, concatenate(concatenate(literal("obj/"), item.name), literal(".o")));
    Bytes depfile = join_path(view, concatenate(concatenate(literal("obj/"), item.name), literal(".d")));
    Bytes dependencies = {};
    if (read_file(depfile, usize(1) << 26, dependencies) != ReadResult::ok) {
        report_line(Error::compile_failed, block.qualified, item.name);
        emit(literal("  no dependency file was written\n"));
        fail_item(tree, item);
        return;
    }
    Bytes outside = {};
    if (!check_dependencies(state, tree, item.block, view, dependencies, outside)) {
        Text detail = {};
        add(detail, item.name);
        add(detail, " ");
        add(detail, outside);
        report_line(Error::outside_view, block.qualified, text_view(detail));
        unlink_path(object);
        fail_item(tree, item);
        return;
    }
    if (!rename_path(object, store_object(state, item.key))) {
        report_line(Error::compile_failed, block.qualified, item.name);
        emit(literal("  the object cannot be moved into the store\n"));
        fail_item(tree, item);
        return;
    }
    Text line = {};
    add(line, "compiled ");
    add(line, block.qualified);
    add(line, " ");
    add(line, item.name);
    add(line, "\n");
    emit_text(line);
    emit(job_output(job));
    u32 existing = 0;
    table_insert(state.compiled_keys, hex_of(item.key, 16), 0, existing);
    item.stage = Stage::ready;
    tree.compiled += 1;
}

// ============================================================================
// Archives, import libraries, images (section 3.5).

Bytes archive_relative(const Block& module) {
    Text text = {};
    add(text, "lib/");
    add(text, from_c(program_rows[module.program - 1].name));
    add(text, "/");
    add(text, module.name);
    add(text, ".a");
    Bytes path = finish(text);
    return path;
}

// Writes an archive whose members are the items of each listed module in
// order, named <module>.<k>.o, through a staging folder of links.
bool write_archive(State& state, Tree& tree, Bytes stage_name, const Vec<u32>& modules, Bytes archive,
                   Bytes subject) {
    Bytes stage = join_path(join_path(tree.directory, literal("stage")), stage_name);
    if (!remove_tree(stage) || !make_directories(stage) || !make_directories(directory_part(archive))) {
        report_line(Error::archive_failed, subject, literal("(the staging folder cannot be made)"));
        return false;
    }
    Vec<Bytes> words = {};
    vec_push(words, concatenate(literal("--format="), from_c(target_rows[tree.target].archive_format)));
    vec_push(words, literal("qcsD"));
    Bytes temporary = concatenate(archive, literal(".new"));
    unlink_path(temporary);
    vec_push(words, temporary);
    for (u32 m = 0; m < modules.count; m += 1) {
        u32 module = modules.data[m];
        const Block& block = state.blocks.data[module];
        for (u32 k = 0; k < tree.item_count[module]; k += 1) {
            const Item& item = tree.items.data[tree.item_first[module] + k];
            Text member = {};
            add(member, block.name);
            add(member, ".");
            add_decimal(member, u64(k) + 1);
            add(member, ".o");
            Bytes member_name = finish(member);
            if (!make_link(store_object(state, item.key), join_path(stage, member_name))) {
                report_line(Error::archive_failed, subject, member_name);
                return false;
            }
            vec_push(words, member_name);
        }
    }
    Vec<Bytes> environment = {};
    Job job = make_job(seed_tool(state, "llvm-ar"), words, stage, environment);
    bool archived = run_one(state, job) && rename_path(temporary, archive);
    if (!archived) {
        report_line(Error::archive_failed, subject, archive);
        report_job(job);
        return false;
    }
    return true;
}

void archive_module(State& state, Tree& tree, u32 module) {
    if (tree.archive[module] != Stage::none) {
        return;
    }
    if (tree.prepare_failed[module]) {
        tree.archive[module] = Stage::failed;
        return;
    }
    if (tree.item_count[module] == 0) {
        tree.archive[module] = Stage::empty;
        return;
    }
    for (u32 k = 0; k < tree.item_count[module]; k += 1) {
        if (tree.items.data[tree.item_first[module] + k].stage != Stage::ready) {
            tree.archive[module] = Stage::failed;
            return;
        }
    }
    const Block& block = state.blocks.data[module];
    Vec<u32> modules = {};
    vec_push(modules, module);
    Bytes archive = join_path(tree.directory, archive_relative(block));
    bool written = write_archive(state, tree, block.qualified, modules, archive, block.qualified);
    tree.archive[module] = written ? Stage::ready : Stage::failed;
    if (!written) {
        tree.failed += 1;
    }
}

// lib/libmir_<program>.a: every module's members in declaration order.
void archive_program(State& state, Tree& tree, u32 number) {
    if (tree.library[number] != Stage::none) {
        return;
    }
    const Program& program = state.programs[number];
    Vec<u32> modules = {};
    for (u32 b = program.first_block; b < program.first_block + program.block_count; b += 1) {
        if (state.blocks.data[b].kind != BlockKind::module) {
            continue;
        }
        if (tree.archive[b] == Stage::failed || tree.archive[b] == Stage::none) {
            tree.library[number] = Stage::failed;
            return;
        }
        if (tree.archive[b] == Stage::ready) {
            vec_push(modules, b);
        }
    }
    if (modules.count == 0) {
        tree.library[number] = Stage::empty;
        return;
    }
    Text archive = {};
    add(archive, tree.directory);
    add(archive, "/lib/libmir_");
    add(archive, program.name);
    add(archive, ".a");
    bool written = write_archive(state, tree, program.name, modules, finish(archive), program.name);
    tree.library[number] = written ? Stage::ready : Stage::failed;
    if (!written) {
        tree.failed += 1;
    }
}

// The import library of one .def link record, made once per tree.
bool import_library(State& state, Tree& tree, const Record& record, Bytes& relative) {
    Bytes definition = state.files.data[record.file].path;
    u32 index = 0;
    if (table_find(tree.implib_index, definition, index)) {
        relative = tree.implib_relative.data[index];
        return tree.implib_stage.data[index] == Stage::ready;
    }
    const Block& block = state.blocks.data[record.block];
    Bytes stem = file_part(record.argument);
    stem = slice(stem, 0, stem.count - 4);
    Text name = {};
    add(name, "implib/");
    add(name, from_c(program_rows[block.program - 1].name));
    add(name, "/");
    add(name, stem);
    add(name, ".lib");
    relative = finish(name);
    Bytes absolute = join_path(tree.directory, relative);
    Bytes temporary = concatenate(absolute, literal(".new"));
    Vec<Bytes> words = {};
    vec_push(words, literal("-m"));
    vec_push(words, from_c(target_rows[tree.target].dlltool_machine));
    vec_push(words, literal("-d"));
    vec_push(words, definition);
    vec_push(words, literal("-l"));
    vec_push(words, temporary);
    Vec<Bytes> environment = {};
    Job job = make_job(seed_tool(state, "llvm-dlltool"), words, tree.directory, environment);
    bool made = make_directories(directory_part(absolute));
    if (made) {
        unlink_path(temporary);
        made = run_one(state, job) && rename_path(temporary, absolute);
    }
    if (!made) {
        report_line(Error::import_library_failed, block.qualified, record.argument);
        report_job(job);
        tree.failed += 1;
    }
    u32 existing = 0;
    table_insert(tree.implib_index, definition, tree.implib_stage.count, existing);
    vec_push(tree.implib_stage, made ? Stage::ready : Stage::failed);
    vec_push(tree.implib_relative, relative);
    return made;
}

Bytes image_relative_path(const Tree& tree, const Block& block) {
    Bytes program = from_c(program_rows[block.program - 1].name);
    Text text = {};
    if (block.kind == BlockKind::test) {
        add(text, "test/");
        add(text, program);
        add(text, "/");
        add(text, block.name);
        add(text, "/");
        add(text, block.name);
    } else {
        add(text, "bin/mir-");
        add(text, program);
        if (!same(block.name, program)) {
            add(text, "-");
            add(text, block.name);
        }
    }
    add(text, from_c(target_rows[tree.target].image_suffix));
    Bytes path = finish(text);
    return path;
}

void fail_image(Tree& tree, u32 index, Error error, Bytes subject, Bytes detail) {
    report_line(error, subject, detail);
    tree.image[index] = Stage::failed;
    tree.failed += 1;
}

void link_image(State& state, Tree& tree, u32 index) {
    if (tree.image[index] != Stage::none) {
        return;
    }
    const Block& block = state.blocks.data[index];
    if (tree.prepare_failed[index]) {
        tree.image[index] = Stage::failed;
        return;
    }
    if (tree.item_count[index] == 0) {
        tree.image[index] = Stage::empty;
        return;
    }
    bool ready = true;
    for (u32 k = 0; k < tree.item_count[index]; k += 1) {
        if (tree.items.data[tree.item_first[index] + k].stage != Stage::ready) {
            ready = false;
        }
    }
    for (u32 position = 0; position < state.sequence.count; position += 1) {
        if (closure_has(state, index, position)) {
            Stage stage = tree.archive[state.sequence.data[position]];
            if (stage != Stage::ready && stage != Stage::empty) {
                ready = false;
            }
        }
    }
    // link words and link texts of the closure, in sequence and record order
    Vec<Bytes> link_words = {};
    Vec<Bytes> link_texts = {};
    for (u32 position = 0; position < state.sequence.count && ready; position += 1) {
        if (!closure_has(state, index, position)) {
            continue;
        }
        const Block& member = state.blocks.data[state.sequence.data[position]];
        for (u32 r = member.first_record; r < member.first_record + member.record_count; r += 1) {
            const Record& record = state.records.data[r];
            bool linking = record.kind == RecordKind::link_word || record.kind == RecordKind::link;
            if (!linking || !condition_applies(record.os, record.arch, tree.target)) {
                continue;
            }
            if (record.kind == RecordKind::link_word) {
                vec_push(link_words, record.argument);
            } else if (record.role == FileRole::link_tbd) {
                vec_push(link_texts, state.files.data[record.file].path);
            } else {
                Bytes relative = {};
                if (import_library(state, tree, record, relative)) {
                    vec_push(link_texts, relative);
                } else {
                    ready = false;
                }
            }
        }
    }
    if (!ready) {
        fail_image(tree, index, Error::link_failed, block.qualified, literal("(not linked: a dependency failed)"));
        return;
    }
    Bytes relative = image_relative_path(tree, block);
    Bytes absolute = join_path(tree.directory, relative);
    Bytes temporary = concatenate(relative, literal(".new"));
    if (!make_directories(directory_part(absolute))) {
        fail_image(tree, index, Error::link_failed, block.qualified, literal("(the image folder cannot be made)"));
        return;
    }
    unlink_path(join_path(tree.directory, temporary));
    Vec<Bytes> words = {};
    const TargetWords& target = state.lock.targets[tree.target];
    for (u32 i = 0; i < target.link.count; i += 1) {
        vec_push(words, target.link.data[i]);
    }
    vec_push(words, literal("-nostdlib++"));
    if (tree.sanitize) {
        for (u32 i = 0; i < target.link_sanitize.count; i += 1) {
            vec_push(words, target.link_sanitize.data[i]);
        }
    }
    for (u32 i = 0; i < link_words.count; i += 1) {
        vec_push(words, link_words.data[i]);
    }
    vec_push(words, literal("-o"));
    vec_push(words, temporary);
    for (u32 k = 0; k < tree.item_count[index]; k += 1) {
        const Item& item = tree.items.data[tree.item_first[index] + k];
        Text object = {};
        add(object, "../store/");
        add_hex(object, item.key, 16);
        add(object, ".o");
        vec_push(words, finish(object));
    }
    for (u32 position = state.sequence.count; position > 0; position -= 1) {
        if (!closure_has(state, index, position - 1)) {
            continue;
        }
        u32 module = state.sequence.data[position - 1];
        if (tree.archive[module] == Stage::ready) {
            vec_push(words, archive_relative(state.blocks.data[module]));
        }
    }
    for (u32 i = 0; i < link_texts.count; i += 1) {
        vec_push(words, link_texts.data[i]);
    }
    Vec<Bytes> environment = {};
    Job job = make_job(seed_tool(state, "clang++"), words, tree.directory, environment);
    bool linked = run_one(state, job) && rename_path(join_path(tree.directory, temporary), absolute);
    if (!linked) {
        fail_image(tree, index, Error::link_failed, block.qualified, relative);
        report_job(job);
        return;
    }
    Text line = {};
    add(line, "linked ");
    add(line, block.qualified);
    add(line, " ");
    add(line, relative);
    add(line, "\n");
    emit_text(line);
    emit(job_output(job));
    tree.image[index] = Stage::ready;
    tree.image_relative[index] = relative;
}

// ============================================================================
// One plan in one tree: prepare every block, compile what the store lacks
// in parallel, then archives, libraries and images in plan order.

bool block_present(State& state, u32 index, u32 target) {
    const Block& block = state.blocks.data[index];
    for (u32 r = block.first_record; r < block.first_record + block.record_count; r += 1) {
        const Record& record = state.records.data[r];
        if (record.kind == RecordKind::source && is_compiled(record.role) &&
            condition_applies(record.os, record.arch, target)) {
            return true;
        }
        if (record.kind == RecordKind::generate) {
            for (u32 o = 0; o < record.output_count; o += 1) {
                if (is_compiled(state.generate_outputs.data[record.first_output + o].role)) {
                    return true;
                }
            }
        }
    }
    return false;
}

struct Needs {
    bool* archive;  // per block: the module and its closure are archived
    bool* image;    // per block: the test or tool is linked
    bool library[31];
};

Needs make_needs(State& state) {
    Needs needs = {};
    needs.archive = take_array<bool>(usize(state.blocks.count) + 1);
    needs.image = take_array<bool>(usize(state.blocks.count) + 1);
    return needs;
}

// The plan's modules as a set over sequence positions.
u64* planned_modules(State& state, const Needs& needs) {
    u64* set = take_array<u64>(state.closure_words);
    for (u32 b = 0; b < state.blocks.count; b += 1) {
        if (!needs.archive[b] && !needs.image[b]) {
            continue;
        }
        u64* row = closure_row(state, b);
        for (u32 w = 0; w < state.closure_words; w += 1) {
            set[w] |= row[w];
        }
    }
    return set;
}

bool set_has(const u64* set, u32 position) {
    bool present = ((set[position >> 6] >> (position & 63)) & 1) != 0;
    return present;
}

bool build_tree(State& state, Tree& tree, const Needs& needs) {
    u32 failures_before = tree.failed;
    u64* modules = planned_modules(state, needs);
    Vec<u32> plan = {};
    for (u32 position = 0; position < state.sequence.count; position += 1) {
        u32 index = state.sequence.data[position];
        const Block& block = state.blocks.data[index];
        bool wanted = block.kind == BlockKind::module ? set_has(modules, position) : needs.image[index];
        if (wanted) {
            vec_push(plan, index);
        }
    }
    for (u32 p = 0; p < plan.count; p += 1) {
        u32 index = plan.data[p];
        bool fresh = !tree.prepared[index];
        if (!prepare_block(state, tree, index) && fresh) {
            tree.failed += 1;
        }
    }
    // the compiles the store cannot serve, in plan order
    Vec<Job> jobs = {};
    Vec<u32> job_items = {};
    for (u32 p = 0; p < plan.count; p += 1) {
        u32 index = plan.data[p];
        if (tree.prepare_failed[index]) {
            continue;
        }
        const Block& block = state.blocks.data[index];
        Bytes view = view_directory(tree, block);
        for (u32 k = 0; k < tree.item_count[index]; k += 1) {
            u32 item_index = tree.item_first[index] + k;
            Item& item = tree.items.data[item_index];
            if (item.stage != Stage::none) {
                continue;
            }
            u32 existing = 0;
            bool compiled_now = table_find(state.compiled_keys, hex_of(item.key, 16), existing);
            bool in_store = file_kind_of(store_object(state, item.key)) == FileKind::regular;
            if (compiled_now || (in_store && !state.options.clean)) {
                item.stage = Stage::ready;
                tree.reused += 1;
                continue;
            }
            Vec<Bytes> words = {};
            compile_words(state, tree, item.role, item.name, words);
            Vec<Bytes> environment = {};
            Job job = make_job(seed_tool(state, compiler_for(item.role)), words, view, environment);
            vec_push(jobs, job);
            vec_push(job_items, item_index);
        }
    }
    run_jobs(state, jobs, 0, jobs.count, state.options.jobs);
    for (u32 j = 0; j < jobs.count; j += 1) {
        finish_compile(state, tree, tree.items.data[job_items.data[j]], jobs.data[j]);
    }
    for (u32 p = 0; p < plan.count; p += 1) {
        u32 index = plan.data[p];
        if (state.blocks.data[index].kind == BlockKind::module) {
            archive_module(state, tree, index);
        }
    }
    for (u32 n = 1; n <= program_count; n += 1) {
        if (needs.library[n]) {
            archive_program(state, tree, n);
        }
    }
    for (u32 p = 0; p < plan.count; p += 1) {
        u32 index = plan.data[p];
        if (state.blocks.data[index].kind != BlockKind::module) {
            link_image(state, tree, index);
        }
    }
    return tree.failed == failures_before;
}

// ============================================================================
// Generators (section 3.4).

bool generate_failed(Bytes subject, Error error, Bytes detail) {
    report_line(error, subject, detail);
    return false;
}

bool run_generate(State& state, Tree& host, Record& record) {
    const Block& module = state.blocks.data[record.block];
    const Block& tool = state.blocks.data[record.target_block];
    Text subject_text = {};
    add(subject_text, module.qualified);
    add(subject_text, " ");
    add_decimal(subject_text, record.ordinal);
    Bytes subject = finish(subject_text);
    Bytes image = join_path(host.directory, host.image_relative[record.target_block]);
    u32 image_file = register_file(state, image);
    const u8* tool_digest = nullptr;
    if (!file_digest(state, image_file, tool_digest)) {
        return generate_failed(subject, Error::generate_failed, tool.qualified);
    }
    Vec<Bytes> words = {};
    for (u32 i = 0; i < record.input_count; i += 1) {
        vec_push(words, state.generate_inputs.data[record.first_input + i].path);
    }
    vec_push(words, literal("--"));
    for (u32 o = 0; o < record.output_count; o += 1) {
        vec_push(words, state.generate_outputs.data[record.first_output + o].name);
    }
    Blake3 hasher = {};
    blake3_begin(hasher);
    hash_field(hasher, literal("seedbuild-generate-1"));
    blake3_update(hasher, tool_digest, 32);
    for (u32 w = 0; w < words.count; w += 1) {
        hash_field(hasher, words.data[w]);
    }
    for (u32 i = 0; i < record.input_count; i += 1) {
        const GenerateInput& input = state.generate_inputs.data[record.first_input + i];
        const u8* digest = nullptr;
        if (!file_digest(state, input.file, digest)) {
            return generate_failed(subject, Error::generate_failed, input.path);
        }
        blake3_update(hasher, digest, 32);
    }
    u8 full[32] = {};
    blake3_finish(hasher, full);
    __builtin_memcpy(record.generate_key, full, 16);
    Bytes stored = generate_store_directory(state, record);
    bool complete = !state.options.clean;
    for (u32 o = 0; o < record.output_count && complete; o += 1) {
        Bytes name = state.generate_outputs.data[record.first_output + o].name;
        complete = file_kind_of(join_path(stored, name)) == FileKind::regular;
    }
    if (complete) {
        record.generate_stage = Stage::ready;
        return true;
    }
    Text work_text = {};
    add(work_text, host.directory);
    add(work_text, "/run/");
    add(work_text, module.qualified);
    add(work_text, ".");
    add_decimal(work_text, record.ordinal);
    Bytes work = finish(work_text);
    if (!remove_tree(work) || !make_directories(work)) {
        return generate_failed(subject, Error::generate_failed, literal("(the work folder cannot be made)"));
    }
    for (u32 i = 0; i < record.input_count; i += 1) {
        const GenerateInput& input = state.generate_inputs.data[record.first_input + i];
        Bytes link_path = join_path(work, input.path);
        bool made = make_directories(directory_part(link_path)) &&
                    make_link(state.files.data[input.file].path, link_path);
        if (!made) {
            return generate_failed(subject, Error::generate_failed, input.path);
        }
    }
    Vec<Bytes> environment = {};
    Job job = make_job(image, words, work, environment);
    if (!run_one(state, job)) {
        report_line(Error::generate_failed, subject, tool.qualified);
        report_job(job);
        return false;
    }
    bool good = true;
    for (u32 o = 0; o < record.output_count; o += 1) {
        Bytes name = state.generate_outputs.data[record.first_output + o].name;
        if (file_kind_of(join_path(work, name)) != FileKind::regular) {
            report_line(Error::generate_output_missing, subject, name);
            good = false;
        }
    }
    Vec<Bytes> directories = {};
    Vec<Bytes> others = {};
    if (!walk_tree(work, directories, others)) {
        return generate_failed(subject, Error::generate_failed, literal("(the work folder cannot be read)"));
    }
    for (u32 d = 0; d < directories.count; d += 1) {
        bool prefix_of_input = false;
        Bytes directory = concatenate(directories.data[d], literal("/"));
        for (u32 i = 0; i < record.input_count; i += 1) {
            if (starts_with(state.generate_inputs.data[record.first_input + i].path, directory)) {
                prefix_of_input = true;
            }
        }
        if (!prefix_of_input) {
            report_line(Error::generate_output_extra, subject, directories.data[d]);
            good = false;
        }
    }
    for (u32 f = 0; f < others.count; f += 1) {
        Bytes name = others.data[f];
        bool declared = false;
        for (u32 i = 0; i < record.input_count; i += 1) {
            if (same(state.generate_inputs.data[record.first_input + i].path, name)) {
                declared = file_kind_of(join_path(work, name)) == FileKind::symlink;
            }
        }
        for (u32 o = 0; o < record.output_count; o += 1) {
            if (same(state.generate_outputs.data[record.first_output + o].name, name)) {
                declared = true;
            }
        }
        if (!declared) {
            report_line(Error::generate_output_extra, subject, name);
            good = false;
        }
    }
    if (!good) {
        return false;
    }
    Bytes incoming = concatenate(stored, literal(".new"));
    if (!remove_tree(incoming) || !make_directories(incoming)) {
        return generate_failed(subject, Error::generate_failed, literal("(the store folder cannot be made)"));
    }
    for (u32 o = 0; o < record.output_count; o += 1) {
        Bytes name = state.generate_outputs.data[record.first_output + o].name;
        if (!rename_path(join_path(work, name), join_path(incoming, name))) {
            return generate_failed(subject, Error::generate_failed, name);
        }
    }
    if (!remove_tree(stored) || !rename_path(incoming, stored)) {
        return generate_failed(subject, Error::generate_failed, literal("(the outputs cannot be stored)"));
    }
    Text line = {};
    add(line, "generated ");
    add(line, subject);
    add(line, "\n");
    emit_text(line);
    emit(job_output(job));
    record.generate_stage = Stage::ready;
    return true;
}

// Runs every generate step the plan's modules need, in ascending sequence
// order, building each tool in the host tree first. A tool's closure
// precedes the module it generates for, so one descending pass collects
// every module involved and ascending order meets every prerequisite.
bool run_generators(State& state, const Needs& needs) {
    u64* set = planned_modules(state, needs);
    for (u32 position = state.sequence.count; position > 0; position -= 1) {
        if (!set_has(set, position - 1)) {
            continue;
        }
        const Block& block = state.blocks.data[state.sequence.data[position - 1]];
        for (u32 r = block.first_record; r < block.first_record + block.record_count; r += 1) {
            const Record& record = state.records.data[r];
            if (record.kind != RecordKind::generate) {
                continue;
            }
            u64* row = closure_row(state, record.target_block);
            for (u32 w = 0; w < state.closure_words; w += 1) {
                set[w] |= row[w];
            }
        }
    }
    Tree& host = tree_for(state, host_target, false);
    for (u32 position = 0; position < state.sequence.count; position += 1) {
        if (!set_has(set, position)) {
            continue;
        }
        const Block& block = state.blocks.data[state.sequence.data[position]];
        for (u32 r = block.first_record; r < block.first_record + block.record_count; r += 1) {
            Record& record = state.records.data[r];
            if (record.kind != RecordKind::generate || record.generate_stage == Stage::ready) {
                continue;
            }
            Needs tool_needs = make_needs(state);
            tool_needs.image[record.target_block] = true;
            build_tree(state, host, tool_needs);
            if (host.image[record.target_block] != Stage::ready) {
                report_line(Error::generate_failed, block.qualified, literal("(its tool was not built)"));
                return false;
            }
            if (!run_generate(state, host, record)) {
                return false;
            }
        }
    }
    return true;
}

// ============================================================================
// Commands.

void summary(const Tree& tree) {
    Text text = {};
    add(text, "seedbuild ");
    add(text, tree.name);
    add(text, ": ");
    add_decimal(text, tree.compiled);
    add(text, " compiled, ");
    add_decimal(text, tree.reused);
    add(text, " reused, ");
    add_decimal(text, tree.failed);
    add(text, " failed\n");
    emit_text(text);
}

bool target_supported(State& state, Bytes& reason) {
    u32 target = state.options.target;
    const TargetWords& words = state.lock.targets[target];
    if (!words.has_compile || !words.has_link) {
        reason = literal("seed.lock has no compile or link record for the target");
        return false;
    }
    if (state.options.sanitize && !words.has_link_sanitize) {
        reason = literal("seed.lock has no link-sanitize record for the target");
        return false;
    }
    return true;
}

void usage_error(Error error, Bytes subject, Bytes detail) {
    Text text = {};
    add(text, "seedbuild: ");
    add(text, error_name(error));
    add(text, " ");
    add(text, subject);
    if (detail.count > 0) {
        add(text, ": ");
        add(text, detail);
    }
    add(text, "\n");
    emit_error(text_view(text));
}

int command_build(State& state, const Vec<Request>& requests) {
    Needs needs = make_needs(state);
    u32 target = state.options.target;
    for (u32 i = 0; i < requests.count; i += 1) {
        const Request& request = requests.data[i];
        if (request.block == whole_program) {
            const Program& program = state.programs[request.program];
            for (u32 b = program.first_block; b < program.first_block + program.block_count; b += 1) {
                BlockKind kind = state.blocks.data[b].kind;
                if (kind == BlockKind::module) {
                    needs.archive[b] = true;
                } else if (block_present(state, b, target)) {
                    needs.image[b] = true;
                }
            }
            needs.library[request.program] = true;
            continue;
        }
        const Block& block = state.blocks.data[request.block];
        if (block.kind == BlockKind::module) {
            needs.archive[request.block] = true;
        } else if (block_present(state, request.block, target)) {
            needs.image[request.block] = true;
        } else {
            usage_error(Error::empty_for_target, block.qualified, from_c(target_rows[target].name));
            return 2;
        }
    }
    if (!run_generators(state, needs)) {
        summary(tree_for(state, host_target, false));
        return 1;
    }
    Tree& tree = tree_for(state, target, state.options.sanitize);
    bool built = build_tree(state, tree, needs);
    summary(tree);
    return built ? 0 : 1;
}

int command_test(State& state, const Vec<Request>& requests) {
    u32 target = state.options.target;
    if (target_rows[target].os != Os::os_linux) {
        usage_error(Error::unsupported_target, from_c(target_rows[target].name),
                    literal("tests run on Linux targets only"));
        return 2;
    }
    Needs needs = make_needs(state);
    for (u32 i = 0; i < requests.count; i += 1) {
        const Request& request = requests.data[i];
        if (request.block == whole_program) {
            const Program& program = state.programs[request.program];
            for (u32 b = program.first_block; b < program.first_block + program.block_count; b += 1) {
                if (state.blocks.data[b].kind == BlockKind::test && block_present(state, b, target)) {
                    needs.image[b] = true;
                }
            }
            continue;
        }
        const Block& block = state.blocks.data[request.block];
        if (block.kind != BlockKind::test) {
            usage_error(Error::bad_name, block.qualified, literal("is not a test"));
            return 2;
        }
        if (!block_present(state, request.block, target)) {
            usage_error(Error::empty_for_target, block.qualified, from_c(target_rows[target].name));
            return 2;
        }
        needs.image[request.block] = true;
    }
    if (!run_generators(state, needs)) {
        return 1;
    }
    Tree& tree = tree_for(state, target, state.options.sanitize);
    bool built = build_tree(state, tree, needs);
    summary(tree);
    // run every linked test, at most --jobs at once, reported in plan order
    Vec<Job> jobs = {};
    Vec<u32> job_blocks = {};
    Vec<Bytes> scratch_folders = {};
    bool prepared = true;
    for (u32 position = 0; position < state.sequence.count; position += 1) {
        u32 index = state.sequence.data[position];
        if (!needs.image[index] || tree.image[index] != Stage::ready) {
            continue;
        }
        const Block& block = state.blocks.data[index];
        Bytes image = join_path(tree.directory, tree.image_relative[index]);
        Bytes folder = directory_part(image);
        Bytes data = join_path(folder, literal("data"));
        Bytes scratch = join_path(join_path(tree.directory, literal("tmp")), block.qualified);
        bool ready = remove_tree(data) && make_directories(data) && remove_tree(scratch) && make_directories(scratch);
        for (u32 r = block.first_record; r < block.first_record + block.record_count && ready; r += 1) {
            const Record& record = state.records.data[r];
            if (record.kind != RecordKind::data) {
                continue;
            }
            Bytes copy = join_path(data, record.argument);
            ready = make_directories(directory_part(copy)) && copy_file(state.files.data[record.file].path, copy);
        }
        if (!ready) {
            report_line(Error::test_failed, block.qualified, literal("(its data or scratch folder cannot be made)"));
            prepared = false;
            continue;
        }
        Vec<Bytes> environment = {};
        vec_push(environment, concatenate(literal("MIR_TEST_DATA="), data));
        vec_push(environment, concatenate(literal("MIR_TEST_TMP="), scratch));
        Vec<Bytes> words = {};
        Bytes program = image;
        if (target == emulated_target) {
            // LeakSanitizer needs ptrace, which qemu-user lacks
            program = literal("/usr/bin/qemu-aarch64");
            vec_push(words, image);
            vec_push(environment, concatenate(literal("QEMU_LD_PREFIX="), state.lock.targets[target].sysroot));
            vec_push(environment, literal("ASAN_OPTIONS=detect_leaks=0"));
        }
        if (state.options.has_filter) {
            vec_push(words, state.options.filter);
        }
        Job job = make_job(program, words, folder, environment);
        vec_push(jobs, job);
        vec_push(job_blocks, index);
        vec_push(scratch_folders, scratch);
    }
    run_jobs(state, jobs, 0, jobs.count, state.options.jobs);
    bool passed = built && prepared;
    for (u32 j = 0; j < jobs.count; j += 1) {
        const Job& job = jobs.data[j];
        const Block& block = state.blocks.data[job_blocks.data[j]];
        if (job_succeeded(job)) {
            emit(job_output(job));
            Text line = {};
            add(line, "test ");
            add(line, block.qualified);
            add(line, " passed\n");
            emit_text(line);
            remove_tree(scratch_folders.data[j]);
            continue;
        }
        Bytes no_detail = {};
        report_line(Error::test_failed, block.qualified, no_detail);
        report_job(job);
        Text line = {};
        add(line, "  MIR_TEST_TMP kept at ");
        add(line, scratch_folders.data[j]);
        add(line, "\n");
        emit_text(line);
        passed = false;
    }
    return passed ? 0 : 1;
}

Bytes kind_word(BlockKind kind) {
    if (kind == BlockKind::module) {
        return literal("module");
    }
    if (kind == BlockKind::test) {
        return literal("test");
    }
    return literal("tool");
}

int command_list(State& state, const Vec<Request>& requests) {
    bool listed[31] = {};
    for (u32 i = 0; i < requests.count; i += 1) {
        u32 number = requests.data[i].program;
        if (listed[number]) {
            continue;
        }
        listed[number] = true;
        const Program& program = state.programs[number];
        for (u32 b = program.first_block; b < program.first_block + program.block_count; b += 1) {
            const Block& block = state.blocks.data[b];
            Text line = {};
            add(line, kind_word(block.kind));
            add(line, " ");
            add(line, block.qualified);
            add(line, " targets");
            bool any = false;
            for (u32 t = 0; t < target_count; t += 1) {
                if (block_present(state, b, t)) {
                    add(line, " ");
                    add(line, from_c(target_rows[t].name));
                    any = true;
                }
            }
            if (!any) {
                add(line, " none");
            }
            add(line, " closure");
            for (u32 position = 0; position < state.sequence.count; position += 1) {
                if (closure_has(state, b, position)) {
                    add(line, " ");
                    add(line, state.blocks.data[state.sequence.data[position]].qualified);
                }
            }
            add(line, "\n");
            emit_text(line);
        }
    }
    return 0;
}

// Epochs (section 3.7), in sequence order; a block's parents, used modules
// and generator tools precede it, so one ascending pass computes them all.
int command_epochs(State& state) {
    u8* epochs = take_array<u8>((usize(state.blocks.count) + 1) * 16);
    for (u32 position = 0; position < state.sequence.count; position += 1) {
        u32 index = state.sequence.data[position];
        const Block& block = state.blocks.data[index];
        Blake3 hasher = {};
        blake3_begin(hasher);
        hash_field(hasher, literal("seedbuild-epoch-1"));
        hash_field(hasher, block.qualified);
        for (u32 r = block.first_record; r < block.first_record + block.record_count; r += 1) {
            const Record& record = state.records.data[r];
            hash_field(hasher, record.text);
            if (record.file != no_index) {
                const u8* digest = nullptr;
                if (!file_digest(state, record.file, digest)) {
                    report_line(Error::path_missing, block.qualified, record.argument);
                    return 1;
                }
                blake3_update(hasher, digest, 32);
            }
            bool referring = record.kind == RecordKind::parent || record.kind == RecordKind::uses ||
                             record.kind == RecordKind::generate;
            if (referring) {
                blake3_update(hasher, epochs + usize(record.target_block) * 16, 16);
            }
            if (record.kind == RecordKind::generate) {
                for (u32 i = 0; i < record.input_count; i += 1) {
                    const GenerateInput& input = state.generate_inputs.data[record.first_input + i];
                    const u8* digest = nullptr;
                    if (!file_digest(state, input.file, digest)) {
                        report_line(Error::path_missing, block.qualified, input.path);
                        return 1;
                    }
                    blake3_update(hasher, digest, 32);
                }
            }
        }
        u8 full[32] = {};
        blake3_finish(hasher, full);
        __builtin_memcpy(epochs + usize(index) * 16, full, 16);
        if (block.kind == BlockKind::module) {
            Text line = {};
            add(line, "epoch ");
            add(line, block.qualified);
            add(line, " ");
            add_hex(line, full, 16);
            add(line, "\n");
            emit_text(line);
        }
    }
    return 0;
}

// ============================================================================
// The command line.

void print_usage() {
    emit_error(literal(
        "usage: seedbuild build <program|program.block>... [options]\n"
        "       seedbuild test <program|program.test>... [--filter <word>] [options]\n"
        "       seedbuild list <program>... [options]\n"
        "       seedbuild epochs <program>... [options]\n"
        "options: --target <x86_64-linux|aarch64-linux|x86_64-macos|aarch64-macos|x86_64-windows|aarch64-windows>\n"
        "         --jobs <n> --sanitize --clean --out <OUT> --root <R>\n"));
}

bool parse_decimal(Bytes text, u32& value) {
    if (text.count == 0 || text.count > 9) {
        return false;
    }
    u32 result = 0;
    for (usize i = 0; i < text.count; i += 1) {
        u8 digit = text.data[i];
        if (digit < '0' || digit > '9') {
            return false;
        }
        result = result * 10 + u32(digit - '0');
    }
    value = result;
    return true;
}

bool parse_options(State& state, int count, char** arguments) {
    Options& options = state.options;
    if (count < 2) {
        return false;
    }
    Bytes command = from_c(arguments[1]);
    if (same(command, literal("build"))) {
        options.command = Command::build;
    } else if (same(command, literal("test"))) {
        options.command = Command::test;
    } else if (same(command, literal("list"))) {
        options.command = Command::list;
    } else if (same(command, literal("epochs"))) {
        options.command = Command::epochs;
    } else {
        return false;
    }
    options.target = host_target;
    options.jobs = 0;
    for (int i = 2; i < count; i += 1) {
        Bytes word = from_c(arguments[i]);
        bool has_value = i + 1 < count;
        if (same(word, literal("--sanitize"))) {
            options.sanitize = true;
        } else if (same(word, literal("--clean"))) {
            options.clean = true;
        } else if (same(word, literal("--target")) && has_value) {
            i += 1;
            options.target = target_number(from_c(arguments[i]));
            if (options.target == no_index) {
                return false;
            }
        } else if (same(word, literal("--jobs")) && has_value) {
            i += 1;
            if (!parse_decimal(from_c(arguments[i]), options.jobs) || options.jobs == 0) {
                return false;
            }
        } else if (same(word, literal("--out")) && has_value) {
            i += 1;
            options.out = from_c(arguments[i]);
            options.has_out = true;
        } else if (same(word, literal("--root")) && has_value) {
            i += 1;
            options.root = from_c(arguments[i]);
            options.has_root = true;
        } else if (same(word, literal("--filter")) && has_value && options.command == Command::test) {
            i += 1;
            options.filter = from_c(arguments[i]);
            options.has_filter = true;
        } else if (word.count > 0 && word.data[0] == '-') {
            return false;
        } else {
            vec_push(options.names, word);
        }
    }
    if (options.names.count == 0) {
        return false;
    }
    if (options.jobs == 0) {
        char* environment = getenv("MIR_JOBS");
        u32 jobs = 0;
        bool given = environment != nullptr && parse_decimal(from_c(environment), jobs) && jobs > 0;
        options.jobs = given ? jobs : 1;
    }
    if (options.jobs > 256) {
        options.jobs = 256;
    }
    return true;
}

Bytes absolute_from(Bytes path, Bytes base) {
    Bytes joined = path;
    if (path.count == 0 || path.data[0] != '/') {
        joined = join_path(base, path);
    }
    Bytes normal = {};
    if (!normalize_lexical(joined, normal)) {
        return joined;
    }
    return normal;
}

int run(State& state, int count, char** arguments) {
    check_program_table();
    state.words = take_array<Bytes>(usize(line_limit) + 1);
    state.read_buffer = take_array<u8>(read_buffer_bytes);
    if (!parse_options(state, count, arguments)) {
        print_usage();
        return 2;
    }
    Options& options = state.options;
    char* home = getenv("HOME");
    state.home = home != nullptr ? from_c(home) : literal("/");
    Bytes here = current_directory();
    state.root = options.has_root ? absolute_from(options.root, here) : absolute_from(here, here);
    prepare_programs(state);
    // the requested names: <program> or <program>.<block>
    Vec<Request> requests = {};
    for (u32 i = 0; i < options.names.count; i += 1) {
        Bytes name = options.names.data[i];
        Bytes program_name = {};
        Bytes block_name = {};
        Bytes no_detail = {};
        if (!parse_reference(name, program_name, block_name)) {
            usage_error(Error::bad_name, name, no_detail);
            return 2;
        }
        bool qualified = program_name.count > 0;
        Bytes requested_program = qualified ? program_name : block_name;
        u32 number = program_number(requested_program);
        if (number == 0) {
            usage_error(Error::unknown_program, name, no_detail);
            return 2;
        }
        bool takes_blocks = options.command == Command::build || options.command == Command::test;
        if (qualified && !takes_blocks) {
            usage_error(Error::bad_name, name, literal("this command takes programs"));
            return 2;
        }
        state.programs[number].reached = true;
        Request request = {};
        request.program = number;
        request.block = qualified ? unresolved_block : whole_program;
        vec_push(requests, request);
    }
    if (options.has_out) {
        state.out = absolute_from(options.out, here);
    } else {
        Text out = {};
        add(out, state.home);
        add(out, "/mir/");
        add(out, state.programs[requests.data[0].program].name);
        add(out, "/out");
        state.out = finish(out);
    }
    char* seed = getenv("MIR_SEED");
    state.seed = seed != nullptr ? from_c(seed) : join_path(state.home, literal("mir/seed"));
    if (!load_and_validate(state)) {
        print_diagnostics(state);
        return 2;
    }
    for (u32 i = 0; i < requests.count; i += 1) {
        Request& request = requests.data[i];
        if (request.block == whole_program) {
            continue;
        }
        Bytes program_name = {};
        Bytes block_name = {};
        parse_reference(options.names.data[i], program_name, block_name);
        u32 index = 0;
        if (!table_find(state.programs[request.program].blocks, block_name, index)) {
            Bytes no_detail = {};
            usage_error(Error::unknown_block, options.names.data[i], no_detail);
            return 2;
        }
        request.block = index;
    }
    if (options.command == Command::list) {
        return command_list(state, requests);
    }
    if (options.command == Command::epochs) {
        return command_epochs(state);
    }
    Bytes compiler = seed_tool(state, "clang++");
    if (file_kind_of(compiler) == FileKind::missing) {
        usage_error(Error::unsupported_target, compiler, literal("no seed compiler; set MIR_SEED"));
        return 2;
    }
    if (!read_seed_lock(state)) {
        return 2;
    }
    Bytes reason = {};
    if (!target_supported(state, reason)) {
        usage_error(Error::unsupported_target, from_c(target_rows[options.target].name), reason);
        return 2;
    }
    if (!make_directories(join_path(state.out, literal("store")))) {
        usage_error(Error::compile_failed, state.out, literal("the output root cannot be made"));
        return 1;
    }
    if (options.command == Command::build) {
        return command_build(state, requests);
    }
    return command_test(state, requests);
}

}  // namespace seedbuild

int main(int count, char** arguments) {
    seedbuild::arena_start();
    seedbuild::State& state = *seedbuild::take_one<seedbuild::State>();
    int status = seedbuild::run(state, count, arguments);
    return status;
}
