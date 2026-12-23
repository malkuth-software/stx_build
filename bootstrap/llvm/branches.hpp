#pragma once

#include "proofs.hpp"
#include "windows.hpp"

namespace stx_boot {
// Why a window could not grow further along its path. Every window is
// counted once, under the first thing that ended it.
struct Ends {
    Cost call{};       // A call, inline assembly or a throwing exit.
    Cost ordered{};    // A volatile, atomic or ordered access.
    Cost effect{};     // Another intrinsic that touches memory.
    Cost marker{};     // A lifetime marker or an assumption. Emits no code.
    Cost opaque{};     // An operation or an access size with no price.
    Cost join{};       // The next block has another way in. Needs a copy.
    Cost handler{};    // The next block is entered by unwinding or address.
    Cost leaves{};     // The path returns or cannot continue.
    Cost jump{};       // The terminator is neither a branch nor a switch.
    Cost limit{};      // The path or the window reached its size limit.
};

struct Paths {
    stx_gate::Record gate{};
    Weighted weighted{};
    Memory memory{};
    Ends ends{};
    Cost paths{};
    Cost blocks{};
    // Successors that could have been joined to a path, but a sibling with
    // at least as many estimated visits was.
    Cost passed_over{};
    // Windows that span a branch, with their sites, and what committing did.
    Cost sites{};
    Cost exits{};
    Cost exits_earlier{};
    Cost changed{};
    Cost risen{};
    Cost risen_loads{};
    // Blocks that received raised work and are marked for the back end.
    Cost settled{};
    // Work in a later block that may not rise, by reason.
    Cost held_loads{};
    Cost held_stores{};
    Cost constrained{};
};

// Orders windows that continue through branches. A path follows the most
// visited successor whose only way in is the block before it, so no block
// is ever copied. Work may rise above a branch where LLVM says it is safe
// to run there. Nothing sinks below one. No exit may get later.
class Branches final {
public:
    void run(llvm::Function& function,const llvm::DataLayout& layout,Proofs& proofs,Paths& totals);
private:
    static constexpr std::size_t block_limit=64U;
    static constexpr std::size_t site_limit=4096U;
    // One block's share of the window: its sites, and the instruction that
    // ends them. The end is itself a site unless it ends the window.
    struct Stretch {
        llvm::Instruction* end{};
        Index first{};
        Index last{};
        Visits visits{};
    };
    std::vector<llvm::BasicBlock*> path_{};
    std::vector<Op> ops_{};
    std::vector<Index> owner_{};
    std::vector<Index> home_{};
    std::vector<Stretch> stretches_{};
    Cost operands_{};
    // Looked up by address and never iterated.
    llvm::DenseMap<const llvm::BasicBlock*,llvm::BasicBlock*> next_{};
    Binder binder_{};
    stx_gate::Planner planner_{stx_gate::Source::planner};

    void link(llvm::Function& function,const llvm::BlockFrequencyInfo& frequencies,Paths& totals);
    void walk(const llvm::DataLayout& layout,Proofs& proofs,Paths& totals);
    void close(llvm::Instruction& end,Visits visits,Proofs& proofs,Paths& totals);
    [[nodiscard]] Index rise(Index site,Proofs& proofs,Paths& totals) const;
    void control(Proofs& proofs,Paths& totals);
    void weigh(stx_gate::Dates& total,std::span<const stx_gate::Dates> exits) const;
    void commit(unsigned settled,Paths& totals);
};
} // namespace stx_boot
