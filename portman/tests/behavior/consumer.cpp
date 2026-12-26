// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// record.hpp is supplied as a textual prefix or precompiled header.
extern "C" unsigned measured_weight_of_the_current_reference_sample(
    const unsigned weight, const unsigned sample) {
    const portman_fixture::Row item{weight, sample};
    const unsigned result = portman_fixture::score(item);
    return result;
}
