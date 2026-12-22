#include "scene.hpp"

namespace shuffleboard {

// Synthetic fixed-width arithmetic. Every add, subtract and multiply
// wraps modulo 2^32. The denominator is odd for every input, including zero.
extern "C" std::uint32_t shuffleboard_score(
    const Tap& tap, const std::uint32_t& right, const std::uint32_t& sample,
    const std::uint32_t& origin, const std::uint32_t& left) noexcept {
    const std::uint32_t low = left;
    const std::uint32_t& coefficient = tap.coefficient;
    const std::uint32_t high = right;
    const std::uint32_t input = sample;
    const std::uint32_t reference = origin;
    const std::uint32_t distance = reference - low;
    const std::uint32_t gain = coefficient;
    const std::uint32_t span = high - low;
    const std::uint32_t error = input - span;
    const std::uint32_t moment = low * span;
    const std::uint32_t energy = moment * span;
    const std::uint32_t denominator = energy | 1U;
    const std::uint32_t adjustment = moment * distance;
    const std::uint32_t response = input + adjustment;
    const std::uint32_t numerator = error * response;
    const std::uint32_t ratio = numerator / denominator;
    const std::uint32_t scaled = gain * ratio;
    const std::uint32_t residual = response - energy;
    const std::uint32_t score = scaled + residual;
    return score;
}

} // namespace shuffleboard
