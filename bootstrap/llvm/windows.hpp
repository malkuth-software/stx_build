#pragma once

#include "binder.hpp"

namespace stx_boot {
enum class Phase { anchors, stalls };

// The gate's ticks multiplied by the estimated visits of their block for
// each entry to its function, in 1/256ths of a tick. For reports only.
struct Weighted {
    stx_gate::Dates before{};
    stx_gate::Dates proposed{};
    stx_gate::Dates committed{};
};

struct Metrics {
    stx_gate::Record gate{};
    Weighted weighted{};
    Memory memory{};
    Cost sites{};
    Cost groups{};
    Cost changed{};
    Cost displaced{};
    Cost across_calls{};
    Cost moved_calls{};
    Cost choices{};
    Cost constrained{};
    Cost capped{};
};

struct Sinking {
    stx_gate::Record gate{};
    Cost branches{};
    Cost delayed{};
    Cost blocks{};
};

struct Exposure {
    Cost fast{};
    Cost padded{};
    // Some window was too large to price.
    bool capped{};
};

class Windows final {
public:
    // Price every window but leave its order, for a run that studies the
    // other stages alone.
    void hold() noexcept { held_=true; }
    // The list contains one complete block, including its terminator.
    // Each pass repacks only that block, keeping all barriers and SSA.
    [[nodiscard]] Exposure run(std::span<Op> block,Phase phase,llvm::AAResults& aliases,Visits visits,
                               Metrics& totals);
    // Delay pure work to the only branch that needs it, where the price
    // of the paths through the two blocks says so.
    void sink(llvm::Function& function,const llvm::DataLayout& layout,llvm::AAResults& aliases,
              Sinking& totals);
private:
    struct Group {
        Index first{};
        Index last{};
        Index calls{};
    };
    struct Delayed {
        llvm::Instruction* instruction{};
        llvm::Instruction* next{};
    };
    std::vector<Index> owner_{};
    std::vector<Group> jobs_{};
    std::vector<Op> sorted_{};
    std::vector<Op> scratch_{};
    std::vector<llvm::Instruction*> pure_{};
    std::vector<Delayed> delayed_{};
    Binder binder_{};
    stx_gate::Planner planner_{stx_gate::Source::planner};
    bool held_{};

    void partition(std::span<Op> block,Index operands,Phase phase);
    void commit(std::span<Op> block,llvm::Instruction& end,Metrics& totals);
    [[nodiscard]] stx_gate::Price measure(llvm::BasicBlock& block,const llvm::DataLayout& layout,
                                           llvm::AAResults& aliases);
    void delay(llvm::BasicBlock& block);
    void restore();
};
} // namespace stx_boot
