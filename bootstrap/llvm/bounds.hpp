#pragma once
#include "network.hpp"
#include <optional>

namespace stx_boot {
// What a finished piece costs its parent. The lower cost is always known.
// An absent upper cost is unknown, and stays unknown in everything built
// from it. Both saturate, and each stays true when it does: a lower cost
// stops at the largest number, an upper cost past it becomes unknown.
struct Bound {
    Cost lower{};
    std::optional<Cost> upper{Cost{0U}};
};
[[nodiscard]] Bound at_least(Cost lower) noexcept;
[[nodiscard]] Bound exactly(Cost cost) noexcept;
// One after the other, with nothing overlapping.
[[nodiscard]] Bound across_drain(const Bound& first,const Bound& second) noexcept;
// Work that waits for both.
[[nodiscard]] Bound wait_for_both(const Bound& left,const Bound& right) noexcept;
// Control takes one of the two.
[[nodiscard]] Bound either_path(const Bound& left,const Bound& right) noexcept;

// What still has to happen from the start of an operation, along the
// values that depend on it. A segment is a stretch between operations that
// keep their place, numbered from the end of the block.
struct Tail {
    Bound cost{};
    Index segment{};
    // The part beyond its segment, for whoever feeds a folded operation.
    Bound outside{};
    bool leaves{};
};
// The number a demand ranks by. An unknown upper cost leaves the lower.
[[nodiscard]] Index ranked(const Bound& cost) noexcept;
// Costs above this say no more than this. The clock of one window has to
// hold the sum of many.
constexpr Index longest_service=1U<<20U;
[[nodiscard]] Index narrowed(Cost cost) noexcept;

// One block's own part of a function's cost. Neighbouring blocks overlap,
// so their finish times do not add to a lower cost. The issue slots they
// need do. The upper cost does add, because running them apart is always
// possible.
struct Passage {
    Cost slots{};
    std::optional<Cost> upper{Cost{0U}};
    bool returns{};
};
// From entry to a return, over a control-flow graph that network was built
// from. A block that can repeat has an unknown upper cost, since no trip
// count is proved here. Paths that never return do not count. The entry is
// node zero.
[[nodiscard]] Bound traverse(const Network& network,std::span<const Passage> blocks,Cost width);
} // namespace stx_boot
