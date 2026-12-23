#pragma once

#include "proofs.hpp"
#include "windows.hpp"

namespace stx_boot {
struct Sinking {
    stx_gate::Record gate{};
    // Blocks that end in a choice with at least one side of their own.
    Cost branches{};
    Cost blocks{};
    Cost sunk{};
    Cost sunk_loads{};
    // Names for a value from the block above, replaced by the value itself.
    Cost renamed{};
    // Work that stays, by the first reason found.
    Cost held_effect{};   // It writes, may not return, or is tied to its place.
    Cost held_needed{};   // More than one way out reads it, or the branch does.
    Cost held_memory{};   // A later write in the block may change what it reads.
    // Some way out would get later, although others would do less. That is
    // refused whatever the others gain.
    Cost held_later{};
    Cost held_price{};    // Refused for another cost, evictions above all.
    Cost held_limit{};    // The block had used up its separate attempts.
    // An identical operation stays in the block, or went elsewhere, or a
    // subtraction would leave the comparison of the same two values. Later
    // passes compute such twins once while they share a block; apart, a
    // path through both computes them twice.
    Cost held_twin{};
    // A load whose neighbour at the next or previous offset of the same
    // object stays, or went elsewhere. Together they may become one pair.
    Cost held_pair{};
    // Instructions no longer run, by estimated visits, in 1/256ths.
    Cost work_removed{};
};

// Moves work down into the only way out that reads it. That takes it off
// every other way out and adds it to none, so no path ever does more. Only
// an operation without effects moves, and never more than to the start of a
// block whose one way in is the block it left. Blocks are taken from the
// entry on, so work can move down through several of them.
class Sinker final {
public:
    void run(llvm::Function& function,const llvm::DataLayout& layout,Proofs& proofs,Windows& windows,
             Lives& lives,const Folds& folds,Sinking& totals);
private:
    // Each separate attempt prices two blocks again.
    static constexpr Index attempt_limit=32U;
    struct Side {
        llvm::BasicBlock* block{};
        stx_gate::Price before{};
        bool touched{};
    };
    struct Move {
        llvm::Instruction* instruction{};
        llvm::Instruction* next{};
        Index side{};
        Lives::Step step{};
    };
    std::vector<Side> sides_{};
    std::vector<Move> moves_{};
    std::vector<const llvm::Instruction*> writers_{};
    std::vector<const llvm::Value*> names_{};
    // The simple loads of the block being walked, with where they read.
    struct Read {
        const llvm::LoadInst* load{};
        const llvm::Value* object{};
        std::int64_t offset{};
        std::uint64_t bytes{};
    };
    std::vector<Read> reads_{};
    // Past this many loads in a block, every load is taken to have a
    // neighbour.
    static constexpr std::size_t read_limit=256U;

    [[nodiscard]] bool prepare(llvm::BasicBlock& block);
    // The one side that contains every reader, or absent.
    [[nodiscard]] Index reader_side(const llvm::Instruction& op,const llvm::DominatorTree& dominators);
    [[nodiscard]] bool overwritten(const llvm::Instruction& op,llvm::AAResults& aliases) const;
    // Whether an operation identical to op is in block, or on a side other
    // than side.
    [[nodiscard]] bool twinned(const llvm::Instruction& op,const llvm::BasicBlock& block,Index side) const;
    void survey(const llvm::BasicBlock& block);
    // Whether a load reads next to another load of the block that is not
    // going to side with it.
    [[nodiscard]] bool partnered(const llvm::LoadInst& load,const llvm::BasicBlock& block,Index side) const;
    // Whether op is such a load, or the only reader of one.
    [[nodiscard]] bool paired(const llvm::Instruction& op,const llvm::BasicBlock& block,Index side) const;
    // The side a moved operation went to, or absent.
    [[nodiscard]] Index moved_to(const llvm::Instruction& op) const noexcept;
    [[nodiscard]] stx_gate::Decision judge(llvm::BasicBlock& block,const stx_gate::Price& old,
                                           const llvm::DataLayout& layout,llvm::AAResults& aliases,Windows& windows,
                                           Lives& lives,const Folds& folds);
    void undo(std::size_t keep,Lives& lives);
    // Moves all it can, or prices each move by itself if separately is set.
    // Returns why the rest stayed.
    [[nodiscard]] Sinking walk(llvm::BasicBlock& block,const stx_gate::Price& old,const llvm::DataLayout& layout,Proofs& proofs,
              Windows& windows,Lives& lives,
                               const Folds& folds,bool separately);
    void settle(llvm::BasicBlock& block,const llvm::BlockFrequencyInfo& frequencies,const Folds& folds,
                Sinking& totals);
};
} // namespace stx_boot
