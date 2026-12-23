#pragma once

#include "lives.hpp"
#include "network.hpp"
#include <gate.hpp>
#include <study.hpp>
#include <llvm/ADT/DenseMap.h>
#include <llvm/Analysis/AliasAnalysis.h>
#include <llvm/IR/DataLayout.h>
#include <llvm/IR/Instructions.h>
#include <llvm/Support/ErrorHandling.h>

namespace stx_boot {
using stx_priroda::Site;
using stx_priroda::Bank;
using stx_priroda::dispatch::Lane;
using stx_priroda::dispatch::Service;
using stx_priroda::dispatch::Version;
// A route that breaks an edge the planner was given stops the compiler.
[[noreturn]] inline void illegal_route(const char* reason) {
    llvm::report_fatal_error(reason);
}

// The bootstrap shapes Arm64 only.
[[nodiscard]] inline stx_priroda::Architecture target() {
    return stx_gate::pricing(stx_priroda::Architecture::arm64);
}

// A folded operation is part of whatever reads it and is not priced.
enum class Kind { fixed, arithmetic, folded, load, store, call, branch };
struct Op {
    llvm::Instruction* instruction{};
    Kind kind{};
    Service service{};
    bool bounded{true};
};

// Pairs of memory accesses in one window, at least one of them a write.
// Each pair is cleared by a NoAlias proof or kept for one stated reason.
// Accesses that are volatile, atomic, ordered or of unknown size never
// reach a pair. They end the window, and are counted as fences.
struct Memory {
    Cost cleared{};
    Cost cleared_by_type{};
    Cost kept_may{};
    Cost kept_must{};
    Cost kept_call{};
    Cost kept_limit{};
    Cost fence_ordered{};
    Cost fence_unsized{};
    Cost fence_call{};
    Cost fence_effect{};
};

[[nodiscard]] Op describe(llvm::Instruction& instruction,const llvm::DataLayout& layout,const Folds& folds);
[[nodiscard]] bool movable(const llvm::Instruction& instruction);
void classify(const llvm::Instruction& op,Memory& totals);
// Whether it stands for an instruction. PHIs, markers and folded
// operations do not.
[[nodiscard]] bool emits(const llvm::Instruction& op,const Folds& folds);
// A conditional or plain branch or a switch.
[[nodiscard]] bool branches(const llvm::Instruction& end);
// Entered by ordinary control only.
[[nodiscard]] bool enterable(const llvm::BasicBlock& block);
[[nodiscard]] bool admissible(Cost length,Cost operands);

// A block with one way in has PHIs with one input. Such a PHI is another
// name for that input. Returns the value behind any number of such names.
[[nodiscard]] const llvm::Value* original(const llvm::Value* value);

// Where a window sits. Values that pass through it and values wanted after
// it are read from here. The lives have been scanned for the block that the
// window starts in, and first and end are positions in it. A window that
// goes on into other blocks takes every outside reader as wanted after it.
struct Setting {
    const Lives& lives;
    const Folds& folds;
    Index first{};
    Index end{};
    bool several{};
};

// Gives the planner the values and the memory order of one window. LLVM
// answers every question about memory before the caller moves anything.
class Binder final {
public:
    // How many values the window's operations read, counted at each.
    [[nodiscard]] Cost reads(std::span<const Op> window,const Folds& folds);
    // owner maps each operation to its planner site, or absent if it is
    // folded. The planner has begun a window with room for every read and
    // one result per operation.
    void bind(std::span<const Op> window,std::span<const Index> owner,const Setting& setting,
              llvm::AAResults& aliases,Memory& totals,stx_gate::Planner& planner);
    // Whether anything outside the window last bound may read this value,
    // directly or through a single-entry PHI.
    [[nodiscard]] bool escapes(const llvm::Value& value);
    // Whether the window last bound contains this operation.
    [[nodiscard]] bool holds(const llvm::Instruction& op) const { return positions_.contains(&op); }
private:
    // Pairs grow with the square of the accesses between two barriers.
    // Past this many, the next access becomes a barrier itself.
    static constexpr std::size_t alias_limit=128U;
    struct Access {
        llvm::MemoryLocation where{};
        Index job{};
        bool writes{};
    };
    // The access before, for linking the next one to it.
    struct Neighbour {
        const llvm::Value* object{};
        std::int64_t offset{};
        std::uint64_t bytes{};
        Index job{absent};
        Kind kind{};
    };
    struct Identity {
        Index group{};
        Version value{};
    };
    std::vector<Access> accesses_{};
    std::vector<const llvm::Value*> names_{};
    std::vector<const llvm::Value*> sources_{};
    // Borrowed since the last bind.
    const Folds* folds_{};
    // Looked up by address and never iterated.
    llvm::DenseMap<const llvm::Value*,Identity> definitions_{};
    llvm::DenseMap<const llvm::User*,Index> positions_{};
    llvm::DenseMap<std::pair<const llvm::Value*,std::int64_t>,Index> lines_{};
    // The load and the store before, each for the next of its kind.
    Neighbour last_load_{};
    Neighbour last_store_{};

    void edge(stx_gate::Planner& planner,Index from,Index to) const;
    void values(std::span<const Op> window,std::span<const Index> owner,const Setting& setting,
                stx_gate::Planner& planner);
    // Names the line of an access whose object and offset are known.
    void place(const llvm::Instruction& access,Index job,stx_gate::Planner& planner);
    // Links an access to the access of its kind before it, other kinds
    // between them aside, if both read, or both write, the same number of
    // bytes of one object at consecutive offsets. Later passes may pair
    // them, so the planner keeps them adjacent where the edges allow.
    void adjoin(const llvm::Instruction& access,Kind kind,Index job,stx_gate::Planner& planner);
    void wall(stx_gate::Planner& planner,Index job,Cost& kept);
    void memory(std::span<const Op> window,std::span<const Index> owner,llvm::AAResults& aliases,
                Memory& totals,stx_gate::Planner& planner);
};
} // namespace stx_boot
