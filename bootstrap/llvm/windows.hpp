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
    // Saves, each with its reload, by estimated visits, in 1/256ths.
    Cost evictions_before{};
    Cost evictions_after{};
};

struct Exposure {
    Cost fast{};
    Cost padded{};
    // Some window was too large to price.
    bool capped{};
};

// Values that a call standing at this position of the block last scanned
// evicts. Nothing for any other operation.
[[nodiscard]] Cost across(const llvm::Instruction& op,Index position,const Lives& lives,const Folds& folds);

class Windows final {
public:
    // Price every window but leave its order, for a run that studies the
    // other stages alone.
    void hold() noexcept { held_=true; }
    // The list contains one complete block, including its terminator.
    // Each pass repacks only that block, keeping all barriers and SSA.
    [[nodiscard]] Exposure run(std::span<Op> block,Phase phase,llvm::AAResults& aliases,Lives& lives,
                               const Folds& folds,Visits visits,Metrics& totals);
    // The price of a block as it stands.
    [[nodiscard]] stx_gate::Price measure(llvm::BasicBlock& block,const llvm::DataLayout& layout,
                                          llvm::AAResults& aliases,Lives& lives,
                                          const Folds& folds);
private:
    struct Group {
        Index first{};
        Index last{};
        Index calls{};
    };
    std::vector<Index> owner_{};
    std::vector<Group> jobs_{};
    std::vector<Op> sorted_{};
    std::vector<Op> scratch_{};
    Binder binder_{};
    Weaver weaver_{};
    std::vector<Weaver::Item> woven_{};
    stx_gate::Planner planner_{stx_gate::Source::planner,illegal_route};
    bool held_{};

    void partition(std::span<Op> block,Index operands,Phase phase);
    void weave(const llvm::Instruction& reader);
    void commit(std::span<Op> block,llvm::Instruction& end,Metrics& totals);
};
} // namespace stx_boot
