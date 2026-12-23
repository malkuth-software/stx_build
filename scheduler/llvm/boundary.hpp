#pragma once
#include "gate.hpp"
#include <optional>

namespace llvm {
class Function;
class MachineBasicBlock;
}

// What the machine stage asks of the level above it, and what it reports
// back. Exactly one definition is linked: detached.cpp when the machine
// stage runs alone, or the bootstrap's IR stage when it is present.
namespace stx_llvm {
// How long the work that depends on a result still takes after it. The
// longest is absent when nothing bounds it. It only ranks work, so a
// saturated number and an unknown one permit nothing.
struct Demand {
    stx_gate::Tick least{};
    std::optional<stx_gate::Tick> most{stx_gate::Tick{0U}};
};
[[nodiscard]] Demand later_of(const Demand& a,const Demand& b) noexcept;

// What the levels above know about a block: the demand on the values that
// leave it, and on the values handed to the calls inside it.
struct Downstream {
    Demand leaving{};
    Demand calls{};
    bool known{};
};
[[nodiscard]] Downstream downstream(const llvm::Function& function,const llvm::MachineBasicBlock* block) noexcept;

// One finished region. Without a price the region kept its incoming order
// and decision is empty. A region strays if LLVM's queue never offered the
// wanted instruction in time. final is the price of the picks as made.
struct Outcome {
    stx_gate::Decision decision{};
    stx_gate::Price final{};
    unsigned nodes{};
    unsigned picks{};
    unsigned choices{};
    unsigned departures{};
    // Results given a demand from beyond the region, and how many of those
    // have no known longest demand.
    unsigned signals{};
    unsigned open_signals{};
    unsigned strays{};
    bool priced{};
    // The plan won, but LLVM's hazards made it impossible part of the way.
    bool abandoned{};
    // The picks as made would not have been accepted against the incoming
    // order. Only a strayed region can end up here.
    bool broke_rule{};
};
void report(const Outcome& outcome) noexcept;
} // namespace stx_llvm
