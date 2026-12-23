#pragma once

#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/Analysis/TargetTransformInfo.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <vector>

namespace stx_boot {
// Operations that normally become part of the instruction that reads them,
// such as an address computed from a base and an offset. LLVM's own cost
// query for the target decides which. They take no place on the line and
// no register. Whoever reads one really reads what it was made from.
//
// The answer is asked once for a function and kept, so that every stage
// means the same operations by it wherever they are moved.
class Folds final {
public:
    void build(const llvm::Function& function,const llvm::TargetTransformInfo& costs);
    [[nodiscard]] bool has(const llvm::Value& value) const;
    [[nodiscard]] std::size_t size() const noexcept { return folded_.size(); }
    // What a reader of this value reads: through folded operations and
    // through single-entry PHIs, which are only names. Constants are left
    // out. Each value is listed once, in the order the operands name them.
    void sources(const llvm::Value& value,std::vector<const llvm::Value*>& out) const;
private:
    // Looked up by address and never iterated.
    llvm::DenseSet<const llvm::Value*> folded_{};
};

// Puts folded operations back into a new order. Each goes directly before
// the first operation that reads it.
class Weaver final {
public:
    void clear();
    void add(llvm::Instruction& op,unsigned home,bool pinned);
    [[nodiscard]] std::size_t size() const noexcept { return items_.size(); }
    [[nodiscard]] bool contains(const llvm::Value& op) const { return numbers_.contains(&op); }
    struct Item {
        llvm::Instruction* instruction{};
        unsigned home{};
        // Someone on the way out of its block reads it.
        bool pinned{};
        bool placed{};
    };
    [[nodiscard]] Item& item(const std::size_t index) { return items_[index]; }
    // Lists what this reader needs and is not placed yet, sources first.
    void before(const llvm::Instruction& reader,std::vector<Item>& out);
    // Lists the pinned ones of this block and earlier ones, or all.
    void leaving(unsigned home,std::vector<Item>& out);
    void rest(std::vector<Item>& out);
private:
    struct Step {
        unsigned item{};
        unsigned operand{};
    };
    std::vector<Item> items_{};
    std::vector<Step> steps_{};
    // Looked up by address and never iterated.
    llvm::DenseMap<const llvm::Value*,unsigned> numbers_{};
    void place(unsigned index,std::vector<Item>& out);
};
} // namespace stx_boot
