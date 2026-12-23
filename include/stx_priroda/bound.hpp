#pragma once
#include "encoder.hpp"
#include <optional>

namespace stx_priroda {

// How often a piece runs. The least count never exceeds the greatest.
class Visits final {
public:
    [[nodiscard]] static Visits exactly(Count number) noexcept;
    [[nodiscard]] static Visits between(Count least,Count greatest);
    [[nodiscard]] Count least() const noexcept { return least_; }
    [[nodiscard]] Count greatest() const noexcept { return greatest_; }
private:
    Visits(Count least,Count greatest) noexcept : least_(least),greatest_(greatest) {}
    Count least_;
    Count greatest_;
};

// What a finished piece costs its parent. The lower cost is always known.
// The rest is stored as the distance above it, so an upper cost below the
// lower one has no representation. An absent distance is an unknown upper.
class Bound final {
public:
    [[nodiscard]] static Bound exact(Tick cost) noexcept;
    [[nodiscard]] static Bound within(Tick lower,Tick above);
    [[nodiscard]] static Bound at_least(Tick lower) noexcept;

    [[nodiscard]] Tick lower() const noexcept { return lower_; }
    [[nodiscard]] std::optional<Tick> upper() const noexcept;
    [[nodiscard]] bool bounded() const noexcept { return above_.has_value(); }
private:
    Bound(Tick lower,std::optional<Tick> above) noexcept : lower_(lower),above_(above) {}
    Tick lower_;
    std::optional<Tick> above_;
};

// Overflow throws std::overflow_error. It never becomes an unknown upper,
// which would hide a bad input behind a legal state.
//
// Two pieces with a drain between them. Nothing overlaps, so both ends add.
[[nodiscard]] Bound across_drain(Bound first,Bound second);
// Two pieces that may overlap. Path is the longest dependent path through
// both at their lower costs. A sum would not be a lower bound here. It is
// still an upper one, since running them apart is always possible. Throws
// std::invalid_argument if path exceeds the sum of the lower costs.
[[nodiscard]] Bound overlapping(Bound first,Bound second,Tick path);
// Work that waits for both inputs: the larger of each end.
[[nodiscard]] Bound wait_for_both(Bound left,Bound right) noexcept;
// Control that takes one of two paths: the smaller lower cost and the
// larger upper cost.
[[nodiscard]] Bound either_path(Bound left,Bound right) noexcept;
[[nodiscard]] Bound repeat(Bound piece,Visits visits);

// One order's price. Stretch is its finish with every delay at its upper
// cost and a stated long one where there is none.
struct Claim {
    Bound time;
    Pressure peak{};
    Tick stretch{};
};

// Both banks within the budget. A value of unknown bank has no budget.
[[nodiscard]] bool fits(Pressure peak,Budget limits) noexcept;
// Registers beyond the budget, both banks together.
[[nodiscard]] Tick excess(Pressure peak,Budget limits) noexcept;

// Rules 1 and 2 of the project design. An order that fits replaces one
// that does not, whatever their times. Otherwise nothing may rise: neither
// cost, nor a bank's excess, nor the stretch if both upper costs are
// unknown. A peak inside the budget may.
[[nodiscard]] bool worsens(const Claim& before,const Claim& after,Budget limits) noexcept;
// Not worse, and something fell. A lower peak counts if no bank paid for
// it, so no two orders can each improve on the other.
[[nodiscard]] bool improves(const Claim& before,const Claim& after,Budget limits) noexcept;

} // namespace stx_priroda
