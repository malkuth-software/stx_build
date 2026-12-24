// MIR.Core module 7, `hash`: BLAKE3, unkeyed, 32-byte output. The chunk
// state and the chaining-value stack follow reference_impl.rs; whole runs of
// chunks at a chunk boundary go to the lane-parallel kernels of
// hash_blake3.hpp (scalar and 128-bit instantiated here, 256-bit in
// hash_avx2.cpp), whose results are identical by construction.

#include "mir/core/hash.hpp"

#include "hash_blake3.hpp"

#include "mir/core/simd.hpp"
#include "mir/core/simd_tiers.hpp"

#if defined(__x86_64__) || defined(_M_X64)
#define MIR_HASH_X86_64 1
#endif

namespace mir::core::blake3 {

#if defined(MIR_HASH_X86_64)

// Defined in hash_avx2.cpp inside functions marked
// target("avx2,fma,bmi,bmi2,f16c"); called only at Level::vector256, which
// exists only when simd::hardware_level() reports it. The mangled names
// carry the parameter types, so a mismatch fails at the link.
void hash_chunks_256(const u8* input, u64 counter, ChainingValue* out);
void hash_parents_256(const ChainingValue* children, ChainingValue* out);

#endif

namespace {

using simd::Level;
using simd::Tier128;
using simd::TierScalar;

// ---- The private layout of Hasher::state ---------------------------------
//
// [0, head_bytes): a HasherHead, copied in and out whole.
// [stack_offset, stack_offset + 32 * hash_stack_depth): the chaining-value
// stack, entry i at stack_offset + 32 i, copied one entry at a time; the
// entries at and above `stack_depth` are unspecified.

// The state outside the stack. `chunk_counter` is the index of the current
// chunk and the number of completed chunks; the current chunk holds
// 64 * blocks_compressed + block_length bytes (0..1024), of which the last
// block_length (0..64) are buffered in `block` (bytes beyond them
// unspecified) and the rest compressed into `chunk_cv`. A buffered block is
// compressed, and a full chunk completed, only when more input arrives, so
// the last chunk is never completed before finish. `stack_depth` is the
// population count of chunk_counter: the stack holds the chaining value of
// one complete subtree per set bit, largest first.
struct HasherHead {
    u32 chunk_cv[8];
    u8 block[64];
    u64 chunk_counter;
    u32 block_length;
    u32 blocks_compressed;
    u32 stack_depth;
    Level level;
};

constexpr usize head_bytes = 128;
constexpr usize stack_offset = head_bytes;

static_assert(sizeof(HasherHead) <= head_bytes, "the head fits its region");
static_assert(stack_offset + hash_stack_depth * sizeof(ChainingValue) <= hasher_state_bytes, "the stack fits Hasher::state");

[[nodiscard]] HasherHead read_head(const Hasher& hasher) {
    HasherHead head = {};
    __builtin_memcpy(&head, hasher.state, sizeof(HasherHead));
    return head;
}

void write_head(Hasher& hasher, const HasherHead& head) {
    __builtin_memcpy(hasher.state, &head, sizeof(HasherHead));
}

[[nodiscard]] ChainingValue read_stack(const Hasher& hasher, u32 index) {
    ChainingValue entry = {};
    __builtin_memcpy(&entry, hasher.state + stack_offset + index * sizeof(ChainingValue), sizeof(ChainingValue));
    return entry;
}

void write_stack(Hasher& hasher, u32 index, const ChainingValue& entry) {
    __builtin_memcpy(hasher.state + stack_offset + index * sizeof(ChainingValue), &entry, sizeof(ChainingValue));
}

// ---- Single nodes, scalar ------------------------------------------------

// A node before its last compression (the reference's Output): the input
// chaining value, the block as words, the counter, block length and flags.
struct Node {
    u32 input_cv[8];
    u32 block_words[16];
    u64 counter;
    u32 block_length;
    u32 flags;
};

// cv := the first eight words of compress(cv, block, counter, length, flags).
void compress_block(u32* cv, const u8* block, u64 counter, u32 length, u32 flags) {
    u32 words[16] = {};
    __builtin_memcpy(words, block, sizeof(words));
    u32 counter_low = static_cast<u32>(counter);
    u32 counter_high = static_cast<u32>(counter >> 32);
    compress_lanes<TierScalar>(cv, words, counter_low, counter_high, length, flags);
}

[[nodiscard]] u32 start_flag(const HasherHead& head) {
    if (head.blocks_compressed == 0) {
        return chunk_start;
    }
    return 0;
}

// The current chunk as a node: its buffered block zero-padded, CHUNK_END.
[[nodiscard]] Node chunk_node(const HasherHead& head) {
    u8 padded[64] = {};
    __builtin_memcpy(padded, head.block, head.block_length);
    Node node = {};
    __builtin_memcpy(node.input_cv, head.chunk_cv, sizeof(node.input_cv));
    __builtin_memcpy(node.block_words, padded, sizeof(node.block_words));
    node.counter = head.chunk_counter;
    node.block_length = head.block_length;
    node.flags = start_flag(head) | chunk_end;
    return node;
}

[[nodiscard]] Node parent_node(const ChainingValue& left, const ChainingValue& right) {
    Node node = {};
    __builtin_memcpy(node.input_cv, iv, sizeof(node.input_cv));
    __builtin_memcpy(node.block_words, left.words, sizeof(left.words));
    __builtin_memcpy(node.block_words + 8, right.words, sizeof(right.words));
    node.counter = 0;
    node.block_length = static_cast<u32>(hash_block_bytes);
    node.flags = parent;
    return node;
}

// The chaining value of a node that is not the root.
[[nodiscard]] ChainingValue node_chaining_value(const Node& node) {
    ChainingValue cv = {};
    __builtin_memcpy(cv.words, node.input_cv, sizeof(cv.words));
    u32 counter_low = static_cast<u32>(node.counter);
    u32 counter_high = static_cast<u32>(node.counter >> 32);
    compress_lanes<TierScalar>(cv.words, node.block_words, counter_low, counter_high, node.block_length, node.flags);
    return cv;
}

// The first 32 output bytes of the root node: output block 0, so the counter
// is 0 whatever the node's own counter, and ROOT is added to its flags.
[[nodiscard]] Digest root_digest(const Node& node) {
    u32 words[8] = {};
    __builtin_memcpy(words, node.input_cv, sizeof(words));
    u32 zero = 0;
    compress_lanes<TierScalar>(words, node.block_words, zero, zero, node.block_length, node.flags | root);
    Digest result = {};
    for (usize i = 0; i != 8; ++i) {
        store_le32(result.bytes + 4 * i, words[i]);
    }
    return result;
}

// ---- The chunk state -----------------------------------------------------

void start_chunk(HasherHead& head, u64 counter) {
    __builtin_memcpy(head.chunk_cv, iv, sizeof(head.chunk_cv));
    head.chunk_counter = counter;
    head.block_length = 0;
    head.blocks_compressed = 0;
}

[[nodiscard]] usize chunk_length(const HasherHead& head) {
    usize length = head.blocks_compressed * hash_block_bytes + head.block_length;
    return length;
}

// Appends `count` bytes at `at` to the current chunk; requires
// count <= 1024 - chunk_length(head). A full buffered block is compressed
// only when more bytes for it arrive.
void chunk_absorb(HasherHead& head, const u8* at, usize count) {
    while (count != 0) {
        if (head.block_length == hash_block_bytes) {
            compress_block(head.chunk_cv, head.block, head.chunk_counter, static_cast<u32>(hash_block_bytes), start_flag(head));
            head.blocks_compressed += 1;
            head.block_length = 0;
        }
        usize room = hash_block_bytes - head.block_length;
        usize take = minimum(count, room);
        __builtin_memcpy(head.block + head.block_length, at, take);
        head.block_length += static_cast<u32>(take);
        at += take;
        count -= take;
    }
}

// ---- The chaining-value stack --------------------------------------------

// Pushes `cv`, the chaining value of a complete subtree of 2^height chunks
// ending at completed chunk total - 1 (total, a multiple of 2^height, is the
// number of completed chunks with it), merging completed siblings: while
// (total >> height) is even, the top of the stack is this subtree's left
// sibling and the two become their parent. Chunk by chunk (height 0) this is
// the reference's add_chunk_chaining_value; a whole run at once leaves the
// same stack. More input follows every push, so no merged parent is the root.
void push_subtree(Hasher& hasher, HasherHead& head, ChainingValue cv, u64 total, u32 height) {
    u64 position = total >> height;
    while ((position & 1) == 0) {
        require(head.stack_depth != 0, MIR_SITE);
        head.stack_depth -= 1;
        ChainingValue left = read_stack(hasher, head.stack_depth);
        cv = node_chaining_value(parent_node(left, cv));
        position = position >> 1;
    }
    require(head.stack_depth < hash_stack_depth, MIR_SITE);
    write_stack(hasher, head.stack_depth, cv);
    head.stack_depth += 1;
}

// ---- Runs of whole chunks, lane-parallel ---------------------------------

// The longest run hashed as one subtree: 64 chunks (64 KiB of input), whose
// chaining values (2 KiB) live on the stack of subtree_chaining_value.
// Longer inputs are consecutive aligned runs; the stack joins them.
constexpr usize max_run_chunks = 64;
// The shortest run worth the parallel path: the 128-bit tier's lanes.
constexpr usize min_run_chunks = 4;

// The widest tier available at `level` with no more lanes than `nodes`.
[[nodiscard]] Level tier_for(Level level, usize nodes) {
    if (level == Level::vector256 && nodes >= 8) {
        return Level::vector256;
    }
    if (level != Level::scalar && nodes >= 4) {
        return Level::vector128;
    }
    return Level::scalar;
}

[[nodiscard]] usize lanes_at(Level tier) {
    switch (tier) {
    case Level::scalar:
        return 1;
    case Level::vector128:
        return 4;
    case Level::vector256:
        return 8;
    }
    trap(Fault::unreachable, MIR_SITE);
}

// lanes_at(tier) chunks at `input` into out[0 .. lanes).
void chunks_at(Level tier, const u8* input, u64 counter, ChainingValue* out) {
    switch (tier) {
    case Level::scalar:
        hash_chunks_kernel<TierScalar>(input, counter, out);
        return;
    case Level::vector128:
        hash_chunks_kernel<Tier128>(input, counter, out);
        return;
    case Level::vector256:
#if defined(MIR_HASH_X86_64)
        hash_chunks_256(input, counter, out);
        return;
#else
        break;
#endif
    }
    trap(Fault::unreachable, MIR_SITE);
}

// lanes_at(tier) parents of children[0 .. 2 lanes) into out[0 .. lanes);
// `out` may be `children`.
void parents_at(Level tier, const ChainingValue* children, ChainingValue* out) {
    switch (tier) {
    case Level::scalar:
        hash_parents_kernel<TierScalar>(children, out);
        return;
    case Level::vector128:
        hash_parents_kernel<Tier128>(children, out);
        return;
    case Level::vector256:
#if defined(MIR_HASH_X86_64)
        hash_parents_256(children, out);
        return;
#else
        break;
#endif
    }
    trap(Fault::unreachable, MIR_SITE);
}

// The chaining value of the complete subtree of `chunks` whole chunks at
// `input` (a power of two, min_run_chunks..max_run_chunks), the first with
// chunk counter `counter`: the chunks in groups of the widest tier's lanes,
// then each level of parents the same way, reduced in place in `nodes`.
// The groups divide every level exactly, all counts being powers of two.
// In place is safe: the group at m >= lanes writes nodes[m, m + lanes),
// below the children it reads from 2m, and the group at 0 loads before it
// stores.
[[nodiscard]] ChainingValue subtree_chaining_value(Level level, const u8* input, usize chunks, u64 counter) {
    ChainingValue nodes[max_run_chunks] = {};
    usize done = 0;
    while (done != chunks) {
        Level tier = tier_for(level, chunks - done);
        chunks_at(tier, input + done * hash_chunk_bytes, counter + done, nodes + done);
        done += lanes_at(tier);
    }
    usize count = chunks;
    while (count != 1) {
        usize pairs = count / 2;
        usize merged = 0;
        while (merged != pairs) {
            Level tier = tier_for(level, pairs - merged);
            parents_at(tier, nodes + 2 * merged, nodes + merged);
            merged += lanes_at(tier);
        }
        count = pairs;
    }
    return nodes[0];
}

// The whole chunks to hash as one subtree from a chunk boundary with
// `remaining` input bytes: the largest power of two P <= max_run_chunks with
// P * 1024 < remaining (a byte stays for the chunk state, so the last chunk
// is never inside a run) and counter % P == 0 (the run is a complete
// subtree of the final tree: its last chunk's completion merges all P). Zero
// when P < min_run_chunks, and at the scalar level, which hashes chunk by
// chunk exactly as the reference does.
[[nodiscard]] usize run_chunks(Level level, u64 counter, usize remaining) {
    if (level == Level::scalar || remaining <= hash_chunk_bytes) {
        return 0;
    }
    usize available = (remaining - 1) / hash_chunk_bytes;
    usize run = max_run_chunks;
    while (run > available || (counter & (run - 1)) != 0) {
        run = run / 2;
    }
    if (run < min_run_chunks) {
        return 0;
    }
    return run;
}

void begin_with(Hasher& hasher, Level runnable) {
    HasherHead head = {};
    start_chunk(head, 0);
    head.stack_depth = 0;
    head.level = runnable;
    write_head(hasher, head);
}

} // namespace
} // namespace mir::core::blake3

namespace mir::core {

void Hasher::begin() {
    blake3::begin_with(*this, simd::selected_level());
}

void Hasher::begin_at(simd::Level level) {
    simd::Level runnable = minimum(level, simd::hardware_level());
    blake3::begin_with(*this, runnable);
}

void Hasher::update(Bytes bytes) {
    blake3::HasherHead head = blake3::read_head(*this);
    const u8* at = bytes.data;
    usize remaining = bytes.count;
    while (remaining != 0) {
        usize absorbed = blake3::chunk_length(head);
        if (absorbed == hash_chunk_bytes) {
            // Complete and followed by more input, so not the root.
            blake3::ChainingValue cv = blake3::node_chaining_value(blake3::chunk_node(head));
            u64 total = head.chunk_counter + 1;
            blake3::push_subtree(*this, head, cv, total, 0);
            blake3::start_chunk(head, total);
            absorbed = 0;
        }
        usize run = 0;
        if (absorbed == 0) {
            run = blake3::run_chunks(head.level, head.chunk_counter, remaining);
        }
        if (run != 0) {
            blake3::ChainingValue cv = blake3::subtree_chaining_value(head.level, at, run, head.chunk_counter);
            u64 total = head.chunk_counter + run;
            blake3::push_subtree(*this, head, cv, total, trailing_zeros(run));
            blake3::start_chunk(head, total);
            usize consumed = run * hash_chunk_bytes;
            at += consumed;
            remaining -= consumed;
        } else {
            usize room = hash_chunk_bytes - absorbed;
            usize take = minimum(remaining, room);
            blake3::chunk_absorb(head, at, take);
            at += take;
            remaining -= take;
        }
    }
    blake3::write_head(*this, head);
}

// The current chunk, then each subtree on the stack from the top, as in the
// reference's finalize: the node built last is the root.
Digest Hasher::finish() const {
    blake3::HasherHead head = blake3::read_head(*this);
    blake3::Node node = blake3::chunk_node(head);
    u32 index = head.stack_depth;
    while (index != 0) {
        index -= 1;
        blake3::ChainingValue right = blake3::node_chaining_value(node);
        blake3::ChainingValue left = blake3::read_stack(*this, index);
        node = blake3::parent_node(left, right);
    }
    Digest result = blake3::root_digest(node);
    return result;
}

// `hasher` is written by begin before anything reads it; its 2 KiB are not
// cleared first.
Digest digest(Bytes bytes) {
    Hasher hasher;
    hasher.begin();
    hasher.update(bytes);
    Digest result = hasher.finish();
    return result;
}

Digest digest_at(simd::Level level, Bytes bytes) {
    Hasher hasher;
    hasher.begin_at(level);
    hasher.update(bytes);
    Digest result = hasher.finish();
    return result;
}

void IdentityBuilder::begin(IdentityKind kind) {
    hasher.begin();
    u8 prefix[1] = {static_cast<u8>(kind)};
    Bytes kind_byte = {prefix, 1};
    hasher.update(kind_byte);
}

void IdentityBuilder::update(Bytes bytes) {
    hasher.update(bytes);
}

Identity IdentityBuilder::finish() const {
    Digest full = hasher.finish();
    Identity result = {};
    __builtin_memcpy(result.bytes, full.bytes, sizeof(result.bytes));
    return result;
}

Identity identity(IdentityKind kind, Bytes bytes) {
    IdentityBuilder builder;
    builder.begin(kind);
    builder.update(bytes);
    Identity result = builder.finish();
    return result;
}

} // namespace mir::core
