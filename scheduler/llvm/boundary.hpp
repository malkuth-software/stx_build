#pragma once
#include "gate.hpp"

namespace llvm {
class Function;
class MachineBasicBlock;
}

// What the machine stage asks of the level above it, and what it reports
// back. Exactly one definition is linked: detached.cpp when the machine
// stage runs alone, or the bootstrap's IR stage when it is present.
namespace stx_llvm {
struct Hints {
    unsigned delay{};
    unsigned output{};
};
[[nodiscard]] Hints hints(const llvm::Function& function,const llvm::MachineBasicBlock* block) noexcept;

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
    unsigned signals{};
    unsigned strays{};
    bool priced{};
    // The picks as made would not have been accepted against the incoming
    // order. Only a strayed region can end up here.
    bool broke_rule{};
};
void report(const Outcome& outcome) noexcept;
} // namespace stx_llvm
