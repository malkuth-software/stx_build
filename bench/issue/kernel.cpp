#include "kernel.hpp"

namespace issue {
// The existing shuffleboard challenge. All arithmetic is unsigned.
// The compiler is free to schedule, fold and allocate as usual.
extern "C" Word issue_score(const Tap& tap,const Word& right,const Word& sample,
                            const Word& origin,const Word& left) noexcept {
    const Word low=left;
    const Word& coefficient=tap.coefficient;
    const Word high=right;
    const Word input=sample;
    const Word reference=origin;
    const Word distance=reference-low;
    const Word gain=coefficient;
    const Word span=high-low;
    const Word error=input-span;
    const Word moment=low*span;
    const Word energy=moment*span;
    const Word denominator=energy|1U;
    const Word adjustment=moment*distance;
    const Word response=input+adjustment;
    const Word numerator=error*response;
    const Word ratio=numerator/denominator;
    const Word scaled=gain*ratio;
    const Word residual=response-energy;
    const Word score=scaled+residual;
    return score;
}
} // namespace issue
