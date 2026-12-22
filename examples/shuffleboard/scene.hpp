#pragma once

#include <cstdint>

namespace shuffleboard {

// All five inputs and the referenced coefficient stay readable throughout
// the call. The reference lets the coefficient change between invocations.
// The function writes no storage. Equal input addresses are allowed.
struct Tap {
    const std::uint32_t& coefficient;
};

extern "C" [[nodiscard]] std::uint32_t shuffleboard_score(
    const Tap& tap, const std::uint32_t& right, const std::uint32_t& sample,
    const std::uint32_t& origin, const std::uint32_t& left) noexcept;

} // namespace shuffleboard
