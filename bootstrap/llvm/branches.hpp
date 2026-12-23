#pragma once

#include "bounds.hpp"
#include "proofs.hpp"
#include "windows.hpp"

namespace stx_boot {
// Looked up by address and never iterated.
using Tails=llvm::DenseMap<const llvm::Instruction*,Tail>;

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
    // Exits that now run fewer instructions, and the instructions of all
    // exits by estimated visits, in 1/256ths.
    Cost exits_shorter{};
    Cost work_before{};
    Cost work_after{};
    // Saves, each with its reload, at the visits of the first block.
    Cost evictions_before{};
    Cost evictions_after{};
    // Work in a later block that stays there, because the ways out above
    // it have no use for it.
    Cost kept_below{};
    Cost changed{};
    Cost risen{};
    Cost risen_loads{};
    // Raised work that LLVM's sinking pass is told to leave in place.
    Cost marked{};
    // Work now done only on the path that reads it.
    Cost sunk{};
    // Work in a later block that may not rise, by reason.
    Cost held_loads{};
    Cost held_stores{};
    Cost constrained{};
};

// Orders windows that continue through branches. A path follows the most
// visited successor whose only way in is the block before it, so no block
// is ever copied. Work sinks below a branch if nothing on the way out reads
// it, and a store never does. It rises above one only in a study, since the
// way out would then run more. No exit may get later or run more.
class Branches final {
public:
    void run(llvm::Function& function,const llvm::DataLayout& layout,Proofs& proofs,
             const Tails& tails,Lives& lives,const Folds& folds,Paths& totals);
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
    // Folded operations of the window, and the finished order with them.
    struct Placed {
        llvm::Instruction* instruction{};
        Index home{};
        Index block{};
        Kind kind{};
    };
    Weaver weaver_{};
    std::vector<Weaver::Item> woven_{};
    std::vector<Placed> sequence_{};
    std::vector<const llvm::Value*> names_{};
    // Borrowed for the length of one run.
    const Tails* tails_{};
    Lives* lives_{};
    const Folds* folds_{};
    // Looked up by address and never iterated.
    llvm::DenseMap<const llvm::BasicBlock*,llvm::BasicBlock*> next_{};
    Binder binder_{};
    stx_gate::Planner planner_{stx_gate::Source::planner,illegal_route};

    void link(llvm::Function& function,const llvm::BlockFrequencyInfo& frequencies,Paths& totals);
    void walk(const llvm::DataLayout& layout,Proofs& proofs,Paths& totals);
    void close(llvm::Instruction& end,Visits visits,Proofs& proofs,Paths& totals);
    [[nodiscard]] Index rise(Index site,Proofs& proofs,Paths& totals) const;
    void control(Proofs& proofs,Paths& totals);
    // Demand on a result beyond the window, at the exits that want it.
    void deliver(Index site,const llvm::DominatorTree& dominators);
    [[nodiscard]] Index exit_of(const llvm::BasicBlock& reader,Index home,const llvm::DominatorTree& dominators) const;
    // Whether an operation has to stay above the branch that ends its block.
    // Someone on the way out may want it, or a PHI below names it.
    [[nodiscard]] bool stays(const llvm::Instruction& op);
    void weave(Index block);
    void arrange();
    void lift(llvm::Instruction& op) const;
    void weigh(stx_gate::Dates& total,Cost& work,std::span<const stx_gate::Exit> exits) const;
    void commit(Paths& totals);
};
} // namespace stx_boot
