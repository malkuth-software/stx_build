// The official BLAKE3 test vectors for hash_test.cpp: for each `input_len`
// of test_vectors/test_vectors.json in https://github.com/BLAKE3-team/BLAKE3
// (CC0 1.0 or Apache-2.0), the first 32 bytes of the unkeyed `hash` field as
// 64 lowercase hexadecimal digits. The input of length n is the bytes
// i mod 251 for i = 0..n-1.
//
// NOT YET COPIED. The seat that wrote this file had no access to the
// repository (no network by rule, no copy on the machine) and does not write
// hashes from memory. Replace each empty string with the file's value
// exactly, and record here the commit of test_vectors.json it came from:
//
//     commit: (to be recorded)
//
// hash_test fails on every entry that is not 64 hexadecimal digits, so the
// suite stays red until this is done.

#include "mir/core/base.hpp"

namespace mir::core {

extern const usize hash_vector_count;
extern const usize hash_vector_lengths[];
extern const char* const hash_vector_hashes[];

const usize hash_vector_lengths[] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8,
    63, 64, 65, 127, 128, 129,
    1023, 1024, 1025, 2048, 2049,
    3072, 3073, 4096, 4097, 5120, 5121, 6144, 6145, 7168, 7169, 8192, 8193,
    16384, 31744, 102400,
};

// In the order of hash_vector_lengths.
const char* const hash_vector_hashes[] = {
    "", "", "", "", "", "", "", "", "",
    "", "", "", "", "", "",
    "", "", "", "", "",
    "", "", "", "", "", "", "", "", "", "", "", "",
    "", "", "",
};

static_assert(sizeof(hash_vector_lengths) / sizeof(hash_vector_lengths[0]) == sizeof(hash_vector_hashes) / sizeof(hash_vector_hashes[0]), "one hash per length");

const usize hash_vector_count = sizeof(hash_vector_lengths) / sizeof(hash_vector_lengths[0]);

} // namespace mir::core
