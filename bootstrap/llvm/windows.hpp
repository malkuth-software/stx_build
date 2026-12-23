#pragma once

#include "network.hpp"
#include <gate.hpp>
#include <llvm/ADT/DenseMap.h>
#include <llvm/Analysis/AliasAnalysis.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/DataLayout.h>

namespace stx_boot {
using stx_priroda::Site;
using stx_priroda::Bank;
using stx_priroda::dispatch::Lane;
using stx_priroda::dispatch::Service;
using stx_priroda::dispatch::Version;

enum class Kind { fixed, arithmetic, load, store, call };
enum class Phase { anchors, stalls };
struct Op {
    llvm::Instruction* instruction{};
    Kind kind{};
    Service service{};
    Index hint{};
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
    Index pressure{};
    Index downstream{};
};

[[nodiscard]] Op describe(llvm::Instruction& instruction,const llvm::DataLayout& layout);
[[nodiscard]] bool movable(const llvm::Instruction& instruction);

class Windows final {
public:
    // The list contains one complete block, including its terminator.
    // Each pass repacks only that block, keeping all barriers and SSA.
    [[nodiscard]] Exposure run(std::span<Op> block,Phase phase,llvm::AAResults& aliases,Visits visits,
                               Metrics& totals);
    // Delay pure work to the only branch that needs it, where the price
    // of the paths through the two blocks says so.
    void sink(llvm::Function& function,const llvm::DataLayout& layout,llvm::AAResults& aliases,
              Sinking& totals);
private:
    // Pairs grow with the square of the accesses between two barriers.
    // Past this many, the next access becomes a barrier itself.
    static constexpr std::size_t alias_limit=128U;
    struct Access {
        llvm::MemoryLocation where{};
        Index job{};
        bool writes{};
    };
    struct Group {
        Index first{};
        Index last{};
        Index calls{};
    };
    struct Identity {
        Index group{};
        Version value{};
    };
    struct Delayed {
        llvm::Instruction* instruction{};
        llvm::Instruction* next{};
    };
    std::vector<Index> owner_{};
    std::vector<Group> jobs_{};
    std::vector<Access> accesses_{};
    std::vector<Op> sorted_{};
    std::vector<Op> scratch_{};
    std::vector<llvm::Instruction*> pure_{};
    std::vector<Delayed> delayed_{};
    // Looked up by address and never iterated.
    llvm::DenseMap<const llvm::Value*,Identity> definitions_{};
    llvm::DenseMap<const llvm::User*,Index> positions_{};
    stx_gate::Planner planner_{};

    void partition(std::span<Op> block,Phase phase);
    void edge(Index from,Index to);
    [[nodiscard]] bool escapes(const llvm::Value& value) const;
    void values(std::span<Op> block,Index operands);
    void wall(Index job,Cost& kept);
    void index(std::span<Op> block,Index operands,llvm::AAResults& aliases,Memory& totals);
    void commit(std::span<Op> block,llvm::Instruction& end,Metrics& totals);
    [[nodiscard]] stx_gate::Price measure(llvm::BasicBlock& block,const llvm::DataLayout& layout,
                                           llvm::AAResults& aliases);
    void delay(llvm::BasicBlock& block);
    void restore();
};
} // namespace stx_boot
