#pragma once

// Private to MIR.Core's number tests: the record of a hand-checked vector,
// defined in number_vectors.cpp and read by number_test.cpp.

#include "mir/core/base.hpp"

namespace mir::core {

// `record` is the float_oracle line format, "op format mode a b c aux
// result flags" (mir/core/tools/float_oracle.c); `source` names where the
// case and its expected value come from; `rules`: 1 x86-64, 2 AArch64,
// 3 both.
struct NumberVector {
    const char* source;
    u8 rules;
    const char* record;
};

extern const Span<const NumberVector> number_vectors;

} // namespace mir::core
