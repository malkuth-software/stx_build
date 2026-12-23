#pragma once

#include "folds.hpp"
#include "network.hpp"
#include <gate.hpp>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/SparseBitVector.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>

namespace stx_boot {
// The register bank of a value, none if it needs no register of its own.
[[nodiscard]] stx_priroda::Bank bank(const llvm::Value& value);

// Which values are live into and out of every block, by the usual walk from
// each use back to the definition. A single-entry PHI is another name for
// its input and is not counted twice. A folded operation keeps no register,
// and what it was made from lives until its readers have read it.
//
// The answer describes the function as it was built, and stays right while
// work moves within a block. Whoever moves an operation from a block to the
// one behind it says so with descend.
class Lives final {
public:
    // The folds are borrowed until the next build.
    void build(const llvm::Function& function,const Folds& folds);
    // False if the function was too large. Then nothing is counted.
    [[nodiscard]] bool known() const noexcept { return known_; }

    // Takes positions from the block's present order.
    void scan(const llvm::BasicBlock& block);
    // Values live just before the operation at this position.
    [[nodiscard]] stx_priroda::Pressure before(Index position) const;
    // Whether the value is still wanted at or after this position.
    [[nodiscard]] bool wanted(const llvm::Value& value,Index position) const;

    // What descend changed, so that it can be taken back.
    struct Step {
        const llvm::BasicBlock* from{};
        const llvm::BasicBlock* to{};
        std::vector<Index> leaves{};
        std::vector<Index> enters{};
        Index result{absent};
        bool result_left{};
        bool result_entered{};
    };
    // op went from one block to the start of the next, whose one way in is
    // that block, and nothing else reads its result before it gets there.
    [[nodiscard]] Step descend(const llvm::Instruction& op,const llvm::BasicBlock& from,const llvm::BasicBlock& to);
    void revert(const Step& step);
private:
    static constexpr Cost mark_limit=Cost{1}<<24U;
    struct Block {
        llvm::SparseBitVector<> in{};
        llvm::SparseBitVector<> out{};
    };
    struct Place {
        Index born{absent};
        Index last{absent};
    };
    // Looked up by address and never iterated.
    llvm::DenseMap<const llvm::Value*,Index> numbers_{};
    llvm::DenseMap<const llvm::BasicBlock*,Index> homes_{};
    std::vector<stx_priroda::Bank> banks_{};
    std::vector<Block> blocks_{};
    std::vector<const llvm::Value*> names_{};
    std::vector<const llvm::BasicBlock*> work_{};
    std::vector<Place> places_{};
    std::vector<Index> scanned_{};
    std::vector<stx_priroda::Pressure> counts_{};
    const Folds* folds_{};
    std::vector<const llvm::Value*> sources_{};
    Index current_{absent};
    Cost marks_{};
    bool known_{};

    [[nodiscard]] Index number(const llvm::Value& value) const;
    void enroll(const llvm::Value& value);
    void trace(const llvm::Value& value,const llvm::BasicBlock& home);
    void reach(const llvm::BasicBlock& block,Index value,const llvm::BasicBlock& home);
};
} // namespace stx_boot
