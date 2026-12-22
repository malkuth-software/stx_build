#include "scene.hpp"

namespace shuffleboard {

// Synthetic fixed-width arithmetic. Every add, subtract and multiply
// wraps modulo 2^32. The denominator is odd for every input, including zero.
extern "C" std::uint32_t shuffleboard_score(
    const Tap& tap, const std::uint32_t& right, const std::uint32_t& sample,
    const std::uint32_t& origin, const std::uint32_t& left) noexcept {
    const std::uint32_t& coefficient = tap.coefficient;     //  0
    const std::uint32_t high = right;                       //  1
    const std::uint32_t input = sample;                     //  2
    const std::uint32_t reference = origin;                 //  3
    const std::uint32_t low = left;                         //  4
    const std::uint32_t span = high - low;                  //  5
    const std::uint32_t moment = low * span;                //  6
    const std::uint32_t distance = reference - low;         //  7
    const std::uint32_t error = input - span;               //  8
    const std::uint32_t energy = moment * span;             //  9
    const std::uint32_t adjustment = moment * distance;     // 10
    const std::uint32_t denominator = energy | 1U;          // 11
    const std::uint32_t gain = coefficient;                 // 12
    const std::uint32_t response = input + adjustment;      // 13
    const std::uint32_t numerator = error * response;       // 14
    const std::uint32_t ratio = numerator / denominator;    // 15
    const std::uint32_t scaled = gain * ratio;              // 16
    const std::uint32_t residual = response - energy;       // 17
    const std::uint32_t score = scaled + residual;          // 18
    return score;
}

} // namespace shuffleboard
