#pragma once

#include <stx_priroda/hierarchy.hpp>

namespace stx_priroda::hierarchy::detail {
enum class Phase : unsigned char { leaf, group, invocation };

struct Layout {
    Tape tape{};
    std::vector<Binding> links{};
    std::vector<Site> positions{};
    std::vector<Count> estimates{};
};

// Reuse a single local inverse map across the bottom-up traversal.
// The maximal index is bounded by maximum_sites. No program owns this scratch.
struct Placement {
    Site site{constant.id};
    Function callee{constant.id};
};
void validate(const Program& original,const Solution& selected,Function id,
              std::vector<Placement>& inverse);

// All indices and masks are relative to this input layout. The caller
// owns both the immutable model and a distinct scratch destination.
void propose(const Layout& input,const Encoder& baseline,Architecture architecture,
             Phase phase,Level& audit,Layout& output);
// Renames every value, binding and estimate for a new order.
void apply(const Layout& input,const std::vector<Site>& order,Layout& output);
[[nodiscard]] Price bound(const Program& input,Function id,const std::vector<Record>& children);

[[nodiscard]] Count begin(const Tape& tape,Count i) noexcept;
[[nodiscard]] Bank bank(const Tape& tape,Count value) noexcept;
[[nodiscard]] bool call(Kind kind) noexcept;
[[nodiscard]] bool movable(Kind kind) noexcept;
[[nodiscard]] bool arithmetic(Kind kind) noexcept;
[[nodiscard]] bool drain(Kind kind) noexcept;

void increment(Pressure& pressure,Bank bank);
void decrement(Pressure& pressure,Bank bank);
[[nodiscard]] Pressure add(Pressure a,Pressure b);
[[nodiscard]] Pressure peak(Pressure a,Pressure b) noexcept;
} // namespace stx_priroda::hierarchy::detail
