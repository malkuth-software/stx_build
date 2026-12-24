// Tests of MIR.Core module 7, `hash`. Two references:
//
// - the official BLAKE3 vectors of hash_vectors.cpp, copied from the BLAKE3
//   repository;
// - `reference_digest` below, a second, deliberately plain transcription of
//   reference_impl.rs (the message permuted between rounds, one chunk at a
//   time, words loaded with load_le32), sharing no code with src/hash*.
//
// The reference is checked against the vectors. Every level this machine
// runs is then checked against both, one-shot and incrementally. Inputs end
// at the last byte of a committed range followed by a reserved, never
// committed page, so a read past the end faults in the test.

#include "mir/core/hash.hpp"
#include "mir/core/os.hpp"
#include "mir/core/simd.hpp"
#include "mir/core/test.hpp"

namespace mir::core {

extern const usize hash_vector_count;
extern const usize hash_vector_lengths[];
extern const char* const hash_vector_hashes[];

namespace {

using simd::Level;

const Level all_levels[3] = {Level::scalar, Level::vector128, Level::vector256};

// The levels this machine runs are all_levels[0 .. supported_levels()).
[[nodiscard]] usize supported_levels() {
    usize count = static_cast<usize>(simd::hardware_level()) + 1;
    return count;
}

// The longest input of any test: the longest vector.
constexpr usize longest_input = 102400;
// The lengths every level is compared over: 0..longest_generated.
constexpr usize longest_generated = 9000;
constexpr usize alignments = 64;
constexpr usize poison_bytes = 64;

// ---- The independent reference (reference_impl.rs) -----------------------

namespace reference {

constexpr u32 iv[8] = {
    0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19,
};
constexpr usize message_permutation[16] = {2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8};
constexpr u32 chunk_start = 1;
constexpr u32 chunk_end = 2;
constexpr u32 parent = 4;
constexpr u32 root = 8;
constexpr usize chunk_length = 1024;
constexpr usize block_length = 64;
constexpr usize stack_capacity = 54;

[[nodiscard]] u32 rotate_right(u32 x, u32 n) {
    u32 rotated = (x >> n) | (x << (32 - n));
    return rotated;
}

void g(u32* state, usize a, usize b, usize c, usize d, u32 mx, u32 my) {
    state[a] = state[a] + state[b] + mx;
    state[d] = rotate_right(state[d] ^ state[a], 16);
    state[c] = state[c] + state[d];
    state[b] = rotate_right(state[b] ^ state[c], 12);
    state[a] = state[a] + state[b] + my;
    state[d] = rotate_right(state[d] ^ state[a], 8);
    state[c] = state[c] + state[d];
    state[b] = rotate_right(state[b] ^ state[c], 7);
}

void round(u32* state, const u32* m) {
    g(state, 0, 4, 8, 12, m[0], m[1]);
    g(state, 1, 5, 9, 13, m[2], m[3]);
    g(state, 2, 6, 10, 14, m[4], m[5]);
    g(state, 3, 7, 11, 15, m[6], m[7]);
    g(state, 0, 5, 10, 15, m[8], m[9]);
    g(state, 1, 6, 11, 12, m[10], m[11]);
    g(state, 2, 7, 8, 13, m[12], m[13]);
    g(state, 3, 4, 9, 14, m[14], m[15]);
}

void permute(u32* m) {
    u32 permuted[16] = {};
    for (usize i = 0; i != 16; ++i) {
        permuted[i] = m[message_permutation[i]];
    }
    for (usize i = 0; i != 16; ++i) {
        m[i] = permuted[i];
    }
}

// The sixteen output words of the compression function.
void compress(const u32* cv, const u32* block, u64 counter, u32 length, u32 flags, u32* out) {
    u32 state[16] = {
        cv[0], cv[1], cv[2], cv[3], cv[4], cv[5], cv[6], cv[7],
        iv[0], iv[1], iv[2], iv[3],
        static_cast<u32>(counter), static_cast<u32>(counter >> 32), length, flags,
    };
    u32 m[16] = {};
    for (usize i = 0; i != 16; ++i) {
        m[i] = block[i];
    }
    for (usize r = 0; r != 7; ++r) {
        round(state, m);
        permute(m);
    }
    for (usize i = 0; i != 8; ++i) {
        state[i] = state[i] ^ state[i + 8];
        state[i + 8] = state[i + 8] ^ cv[i];
    }
    for (usize i = 0; i != 16; ++i) {
        out[i] = state[i];
    }
}

struct Output {
    u32 input_cv[8];
    u32 block[16];
    u64 counter;
    u32 length;
    u32 flags;
};

void chaining_value(const Output& output, u32* cv) {
    u32 words[16] = {};
    compress(output.input_cv, output.block, output.counter, output.length, output.flags, words);
    for (usize i = 0; i != 8; ++i) {
        cv[i] = words[i];
    }
}

[[nodiscard]] Digest root_bytes(const Output& output) {
    u32 words[16] = {};
    compress(output.input_cv, output.block, 0, output.length, output.flags | root, words);
    Digest digest = {};
    for (usize i = 0; i != 8; ++i) {
        store_le32(digest.bytes + 4 * i, words[i]);
    }
    return digest;
}

[[nodiscard]] Output parent_output(const u32* left, const u32* right) {
    Output output = {};
    for (usize i = 0; i != 8; ++i) {
        output.input_cv[i] = iv[i];
        output.block[i] = left[i];
        output.block[8 + i] = right[i];
    }
    output.counter = 0;
    output.length = static_cast<u32>(block_length);
    output.flags = parent;
    return output;
}

struct ChunkState {
    u32 cv[8];
    u64 counter;
    u8 block[64];
    usize block_used;
    usize blocks_compressed;
};

void chunk_start_at(ChunkState& chunk, u64 counter) {
    for (usize i = 0; i != 8; ++i) {
        chunk.cv[i] = iv[i];
    }
    chunk.counter = counter;
    for (usize i = 0; i != 64; ++i) {
        chunk.block[i] = 0;
    }
    chunk.block_used = 0;
    chunk.blocks_compressed = 0;
}

[[nodiscard]] u32 start_flag(const ChunkState& chunk) {
    if (chunk.blocks_compressed == 0) {
        return chunk_start;
    }
    return 0;
}

void block_words(const u8* block, u32* words) {
    for (usize i = 0; i != 16; ++i) {
        words[i] = load_le32(block + 4 * i);
    }
}

void chunk_update(ChunkState& chunk, const u8* input, usize count) {
    usize at = 0;
    while (at != count) {
        if (chunk.block_used == block_length) {
            u32 words[16] = {};
            block_words(chunk.block, words);
            u32 out[16] = {};
            compress(chunk.cv, words, chunk.counter, static_cast<u32>(block_length), start_flag(chunk), out);
            for (usize i = 0; i != 8; ++i) {
                chunk.cv[i] = out[i];
            }
            chunk.blocks_compressed += 1;
            for (usize i = 0; i != 64; ++i) {
                chunk.block[i] = 0;
            }
            chunk.block_used = 0;
        }
        chunk.block[chunk.block_used] = input[at];
        chunk.block_used += 1;
        at += 1;
    }
}

[[nodiscard]] Output chunk_output(const ChunkState& chunk) {
    Output output = {};
    for (usize i = 0; i != 8; ++i) {
        output.input_cv[i] = chunk.cv[i];
    }
    block_words(chunk.block, output.block);
    output.counter = chunk.counter;
    output.length = static_cast<u32>(chunk.block_used);
    output.flags = start_flag(chunk) | chunk_end;
    return output;
}

[[nodiscard]] Digest digest(Bytes input) {
    u32 stack[stack_capacity][8] = {};
    usize depth = 0;
    ChunkState chunk = {};
    chunk_start_at(chunk, 0);
    usize at = 0;
    while (at != input.count) {
        usize used = chunk.blocks_compressed * block_length + chunk.block_used;
        if (used == chunk_length) {
            Output output = chunk_output(chunk);
            u32 cv[8] = {};
            chaining_value(output, cv);
            u64 total = chunk.counter + 1;
            // add_chunk_chaining_value: merge while total_chunks is even.
            while ((total & 1) == 0) {
                depth -= 1;
                Output merged = parent_output(stack[depth], cv);
                chaining_value(merged, cv);
                total = total >> 1;
            }
            for (usize i = 0; i != 8; ++i) {
                stack[depth][i] = cv[i];
            }
            depth += 1;
            chunk_start_at(chunk, chunk.counter + 1);
            used = 0;
        }
        usize take = minimum(chunk_length - used, input.count - at);
        chunk_update(chunk, input.data + at, take);
        at += take;
    }
    Output output = chunk_output(chunk);
    while (depth != 0) {
        depth -= 1;
        u32 cv[8] = {};
        chaining_value(output, cv);
        output = parent_output(stack[depth], cv);
    }
    Digest result = root_bytes(output);
    return result;
}

} // namespace reference

// ---- Inputs and memory ---------------------------------------------------

// splitmix64 (Steele, Lea and Flood, OOPSLA 2014): a fixed-seed source of
// test bytes; the references judge every input.
struct Generator {
    u64 state;
};

[[nodiscard]] u64 generate(Generator& generator) {
    generator.state += 0x9e3779b97f4a7c15;
    u64 z = generator.state;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
    z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
    u64 result = z ^ (z >> 31);
    return result;
}

void fill_generated(MutableBytes bytes, Generator& generator) {
    for (usize index = 0; index != bytes.count; ++index) {
        u64 word = generate(generator);
        bytes[index] = static_cast<u8>(word >> 56);
    }
}

// One reservation: `committed` bytes readable and writable, then one page
// reserved and never committed. Owned by the test that reserves it;
// released by guarded_release.
struct Guarded {
    u8* base;
    usize committed;
    usize reserved;
};

// Room for the longest input at the end and, disjoint from it, an aligned
// copy of the longest generated input with its poison at the start.
[[nodiscard]] Result<Guarded> guarded_reserve() {
    usize page = os::page_bytes();
    usize wanted = maximum(longest_input, 2 * (alignments + longest_generated + poison_bytes));
    Result<usize> committed = align_up(wanted, page);
    if (committed.status != Status::ok) {
        return failure<Guarded>(committed.status);
    }
    usize reserved = committed.value + page;
    Result<u8*> reservation = os::reserve(reserved);
    if (reservation.status != Status::ok) {
        return failure<Guarded>(reservation.status);
    }
    Status commit = os::commit(reservation.value, committed.value);
    if (commit != Status::ok) {
        // The commit's failure is the one reported.
        Status released = os::release(reservation.value, reserved);
        static_cast<void>(released);
        return failure<Guarded>(commit);
    }
    Guarded guarded = {reservation.value, committed.value, reserved};
    return success(guarded);
}

void guarded_release(Test& test, Guarded guarded) {
    Status released = os::release(guarded.base, guarded.reserved);
    MIR_CHECK(test, released == Status::ok);
}

// The `count` bytes ending at the first uncommitted byte.
[[nodiscard]] MutableBytes at_guard(const Guarded& guarded, usize count) {
    MutableBytes bytes = {guarded.base + guarded.committed - count, count};
    return bytes;
}

// The vector input of length `count`: byte i is i mod 251, ending at the guard.
[[nodiscard]] Bytes vector_input(const Guarded& guarded, usize count) {
    MutableBytes bytes = at_guard(guarded, count);
    for (usize index = 0; index != count; ++index) {
        bytes[index] = static_cast<u8>(index % 251);
    }
    return bytes;
}

// ---- Vectors -------------------------------------------------------------

[[nodiscard]] bool hex_value(char digit, u8& value) {
    if (digit >= '0' && digit <= '9') {
        value = static_cast<u8>(digit - '0');
        return true;
    }
    if (digit >= 'a' && digit <= 'f') {
        value = static_cast<u8>(digit - 'a' + 10);
        return true;
    }
    return false;
}

// Decodes exactly 64 lowercase hexadecimal digits; false for anything else,
// an empty (not yet copied) entry included.
[[nodiscard]] bool parse_digest(const char* hex, Digest& out) {
    for (usize index = 0; index != 32; ++index) {
        u8 high = 0;
        u8 low = 0;
        if (hex[2 * index] == 0 || !hex_value(hex[2 * index], high)) {
            return false;
        }
        if (hex[2 * index + 1] == 0 || !hex_value(hex[2 * index + 1], low)) {
            return false;
        }
        out.bytes[index] = static_cast<u8>((high << 4) | low);
    }
    bool terminated = hex[64] == 0;
    return terminated;
}

// Whether a two-piece split of an input of `count` bytes at `split` is
// tested: every split up to 2049 bytes; beyond, the chunk boundaries and the
// block boundaries of the first two chunks and the last chunk, each plus and
// minus one, and both ends.
[[nodiscard]] bool tested_split(usize count, usize split) {
    if (count <= 2049 || split == 0 || split == count) {
        return true;
    }
    usize in_chunk = split % hash_chunk_bytes;
    if (in_chunk <= 1 || in_chunk == hash_chunk_bytes - 1) {
        return true;
    }
    usize in_block = split % hash_block_bytes;
    bool near_block = in_block <= 1 || in_block == hash_block_bytes - 1;
    bool early = split <= 2 * hash_chunk_bytes + 1;
    bool late = count - split <= hash_chunk_bytes + 1;
    bool tested = near_block && (early || late);
    return tested;
}

[[nodiscard]] Digest digest_in_two(Level level, Bytes input, usize split) {
    Bytes prefix = {input.data, split};
    Bytes suffix = {input.data + split, input.count - split};
    Hasher hasher;
    hasher.begin_at(level);
    hasher.update(prefix);
    hasher.update(suffix);
    Digest result = hasher.finish();
    return result;
}

// The reference against each official vector, then every level against
// both, one-shot.
void test_vectors(Test& test) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    usize levels = supported_levels();
    for (usize vector = 0; vector != hash_vector_count; ++vector) {
        Bytes input = vector_input(memory, hash_vector_lengths[vector]);
        Digest official = {};
        bool copied = parse_digest(hash_vector_hashes[vector], official);
        MIR_CHECK(test, copied);
        Digest expected = reference::digest(input);
        if (copied) {
            MIR_CHECK(test, expected == official);
        }
        for (usize level_index = 0; level_index != levels; ++level_index) {
            Digest found = digest_at(all_levels[level_index], input);
            MIR_CHECK(test, found == expected);
            if (copied) {
                MIR_CHECK(test, found == official);
            }
        }
    }
    guarded_release(test, memory);
}

// Every vector input split in two at the tested_split points, and fed one
// byte at a time up to 1025 bytes, at every level, against the reference
// (which test_vectors ties to the official values).
void test_vectors_incremental(Test& test) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    usize levels = supported_levels();
    for (usize vector = 0; vector != hash_vector_count; ++vector) {
        usize count = hash_vector_lengths[vector];
        Bytes input = vector_input(memory, count);
        Digest expected = reference::digest(input);
        for (usize level_index = 0; level_index != levels; ++level_index) {
            Level level = all_levels[level_index];
            for (usize split = 0; split <= count; ++split) {
                if (tested_split(count, split)) {
                    Digest found = digest_in_two(level, input, split);
                    MIR_CHECK(test, found == expected);
                }
            }
            if (count <= 1025) {
                Hasher hasher;
                hasher.begin_at(level);
                for (usize index = 0; index != count; ++index) {
                    Bytes one = {input.data + index, 1};
                    hasher.update(one);
                }
                MIR_CHECK(test, hasher.finish() == expected);
            }
        }
    }
    guarded_release(test, memory);
}

// ---- Levels against the reference ----------------------------------------

// The lengths of the alignment sweep: the edges of a block, a chunk, the
// four- and eight-chunk runs and the longest.
const usize aligned_lengths[13] = {0, 1, 63, 64, 65, 1023, 1024, 1025, 4095, 4096, 4097, 8192, longest_generated};

// Every length 0..9000 of generated bytes ending at the guard (so at every
// alignment the length gives), each level against the reference; then the
// aligned_lengths at every alignment 0..63 followed by poison, each level
// against the reference.
void test_levels_agree(Test& test) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    Generator generator = {0x5eed000000000007};
    MutableBytes source = at_guard(memory, longest_generated);
    fill_generated(source, generator);
    usize levels = supported_levels();
    for (usize count = 0; count <= longest_generated; ++count) {
        Bytes input = at_guard(memory, count);
        Digest expected = reference::digest(input);
        for (usize level_index = 0; level_index != levels; ++level_index) {
            Digest found = digest_at(all_levels[level_index], input);
            MIR_CHECK(test, found == expected);
        }
    }
    for (usize length_index = 0; length_index != 13; ++length_index) {
        usize count = aligned_lengths[length_index];
        Bytes original = {source.data, count};
        Digest expected = reference::digest(original);
        for (usize alignment = 0; alignment != alignments; ++alignment) {
            MutableBytes copied = {memory.base + alignment, count};
            MutableBytes poison = {memory.base + alignment + count, poison_bytes};
            copy(copied, original);
            fill(poison, 0xa5);
            for (usize level_index = 0; level_index != levels; ++level_index) {
                Digest found = digest_at(all_levels[level_index], copied);
                MIR_CHECK(test, found == expected);
            }
        }
    }
    guarded_release(test, memory);
}

// ---- Hasher as a record --------------------------------------------------

const usize state_splits[8] = {0, 1, 64, 1024, 1025, 3000, 4096, 5000};
constexpr usize state_input = 5000;

// finish twice, update, finish: the first two agree with the prefix's
// digest, the last with the whole's.
void test_finish_keeps_state(Test& test) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    Generator generator = {0x5eed000000000008};
    MutableBytes input = at_guard(memory, state_input);
    fill_generated(input, generator);
    Digest whole = reference::digest(input);
    usize levels = supported_levels();
    for (usize level_index = 0; level_index != levels; ++level_index) {
        Level level = all_levels[level_index];
        for (usize split_index = 0; split_index != 8; ++split_index) {
            usize split = state_splits[split_index];
            Bytes prefix = {input.data, split};
            Bytes suffix = {input.data + split, state_input - split};
            Digest prefix_digest = reference::digest(prefix);
            Hasher hasher;
            hasher.begin_at(level);
            hasher.update(prefix);
            Digest first = hasher.finish();
            Digest second = hasher.finish();
            MIR_CHECK(test, first == prefix_digest);
            MIR_CHECK(test, second == prefix_digest);
            hasher.update(suffix);
            MIR_CHECK(test, hasher.finish() == whole);
        }
    }
    guarded_release(test, memory);
}

// A Hasher copied by assignment and by bytes after a prefix continues as
// the original does.
void test_copy_continues(Test& test) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    Generator generator = {0x5eed000000000009};
    MutableBytes input = at_guard(memory, state_input);
    fill_generated(input, generator);
    Digest whole = reference::digest(input);
    usize levels = supported_levels();
    for (usize level_index = 0; level_index != levels; ++level_index) {
        Level level = all_levels[level_index];
        for (usize split_index = 0; split_index != 8; ++split_index) {
            usize split = state_splits[split_index];
            Bytes prefix = {input.data, split};
            Bytes suffix = {input.data + split, state_input - split};
            Hasher original;
            original.begin_at(level);
            original.update(prefix);
            Hasher assigned = original;
            Hasher by_bytes;
            __builtin_memcpy(&by_bytes, &original, sizeof(Hasher));
            original.update(suffix);
            assigned.update(suffix);
            by_bytes.update(suffix);
            MIR_CHECK(test, original.finish() == whole);
            MIR_CHECK(test, assigned.finish() == whole);
            MIR_CHECK(test, by_bytes.finish() == whole);
        }
    }
    guarded_release(test, memory);
}

// ---- Identities ----------------------------------------------------------

const u8 identity_kinds[5] = {0x00, 0x01, 0x7f, 0x80, 0xff};
const usize identity_lengths[8] = {0, 1, 63, 64, 1023, 1024, 1025, 5000};

// identity(kind, bytes) is the first 16 bytes of the reference digest of
// the kind byte followed by the bytes; IdentityBuilder gives it for every
// tested split into two pieces and for three pieces.
void test_identity(Test& test) {
    Result<Guarded> reserved = guarded_reserve();
    MIR_CHECK(test, reserved.status == Status::ok);
    if (reserved.status != Status::ok) {
        return;
    }
    Guarded memory = reserved.value;
    Generator generator = {0x5eed00000000000a};
    for (usize kind_index = 0; kind_index != 5; ++kind_index) {
        u8 kind = identity_kinds[kind_index];
        IdentityKind identity_kind_value = static_cast<IdentityKind>(kind);
        for (usize length_index = 0; length_index != 8; ++length_index) {
            usize count = identity_lengths[length_index];
            MutableBytes prefixed = at_guard(memory, count + 1);
            fill_generated(prefixed, generator);
            prefixed[0] = kind;
            Bytes bytes = {prefixed.data + 1, count};
            Digest full = reference::digest(prefixed);
            Identity expected = {};
            __builtin_memcpy(expected.bytes, full.bytes, sizeof(expected.bytes));

            Identity whole = identity(identity_kind_value, bytes);
            MIR_CHECK(test, whole == expected);

            for (usize split = 0; split <= count; ++split) {
                if (tested_split(count, split)) {
                    Bytes first = {bytes.data, split};
                    Bytes rest = {bytes.data + split, count - split};
                    IdentityBuilder builder;
                    builder.begin(identity_kind_value);
                    builder.update(first);
                    builder.update(rest);
                    MIR_CHECK(test, builder.finish() == expected);
                }
            }

            usize third = count / 3;
            Bytes piece_one = {bytes.data, third};
            Bytes piece_two = {bytes.data + third, third};
            Bytes piece_three = {bytes.data + 2 * third, count - 2 * third};
            IdentityBuilder builder;
            builder.begin(identity_kind_value);
            builder.update(piece_one);
            builder.update(piece_two);
            builder.update(piece_three);
            MIR_CHECK(test, builder.finish() == expected);
        }
    }
    guarded_release(test, memory);
}

// The comparisons: equality on every byte, order lexicographic by unsigned
// byte (0x80 above 0x7f), the first difference deciding.
void test_comparisons(Test& test) {
    Identity low = {};
    Identity high = {};
    high.bytes[15] = 1;
    MIR_CHECK(test, low == low);
    MIR_CHECK(test, low != high);
    MIR_CHECK(test, low < high);
    MIR_CHECK(test, !(high < low));
    MIR_CHECK(test, !(low < low));

    Identity signed_low = {};
    Identity signed_high = {};
    signed_low.bytes[0] = 0x7f;
    signed_high.bytes[0] = 0x80;
    signed_low.bytes[15] = 0xff;
    MIR_CHECK(test, signed_low < signed_high);
    MIR_CHECK(test, !(signed_high < signed_low));

    Digest a = {};
    Digest b = {};
    MIR_CHECK(test, a == b);
    b.bytes[31] = 1;
    MIR_CHECK(test, a != b);
    MIR_CHECK(test, !(a == b));
    a.bytes[31] = 1;
    a.bytes[0] = 1;
    MIR_CHECK(test, a != b);
}

const TestCase hash_cases[] = {
    {"hash_vectors", test_vectors},
    {"hash_vectors_incremental", test_vectors_incremental},
    {"hash_levels_agree", test_levels_agree},
    {"hash_finish_keeps_state", test_finish_keeps_state},
    {"hash_copy_continues", test_copy_continues},
    {"hash_identity", test_identity},
    {"hash_comparisons", test_comparisons},
};

} // namespace

extern const Span<const TestCase> hash_tests = {hash_cases, sizeof(hash_cases) / sizeof(hash_cases[0])};

} // namespace mir::core
