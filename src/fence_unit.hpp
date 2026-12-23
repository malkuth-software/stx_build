#pragma once

#include "fence_graph.hpp"
#include <llvm/Analysis/AliasAnalysis.h>
#include <llvm/Analysis/AssumptionCache.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

// Lowers one LLVM block, or a trace of blocks, to items that carry every fact
// a release may need. LLVM answers all questions of legality here.
namespace stx_fences {

// Lower costs of a callee, valid on every path to a return. longest is zero
// when some path has no known upper cost.
struct Facts {
    Tick blocks{};   // Each callee block still ends by waiting for its work.
    Tick any{};      // Valid even when the callee's own blocks overlap.
    Tick issues{};   // Issue slots.
    Tick longest{};
};

struct Callees {
    std::unordered_map<const llvm::Function*,Facts> local{};
    std::map<std::string,Facts> program{};
    bool complete{};
    [[nodiscard]] const Facts* find(const llvm::CallBase& call) const;
};

enum class Kind : std::uint8_t { arithmetic, load, store, call, note, ordered, terminator };

struct Item {
    const llvm::Instruction* source{};
    Kind kind{};
    Lane lane{};
    Bank bank{Bank::none};
    Tick charge{1U};
    Index home{};
    // The published model lets this call pass independent arithmetic.
    bool movable_today{};
    // An ordinary call whose delay is not an ordered effect.
    bool releasable{};
    bool assume{};
    // Control always reaches the next instruction.
    bool returns{true};
    // May fault or be undefined where the program would not have run it.
    bool guarded{};
    bool reads_memory{};
    bool writes_memory{};
    bool known{};
    Facts callee{};
    // First trace block LLVM allows this item to start in, and the same if
    // every load address were known to be valid.
    Index rise{};
    Index rise_if_valid{};
    std::vector<Index> reads{};
};

// Memory relation between two items: apart is a proof, same is a proof.
enum class Relation : std::uint8_t { apart, may, same };

struct Unit {
    std::vector<const llvm::BasicBlock*> blocks{};
    std::vector<Item> items{};
    std::vector<Bank> inputs{};
    std::vector<unsigned char> exported{};
    std::vector<Tick> leave{};
    // Memory relations, by position among items that touch memory.
    std::vector<Index> slot{};
    std::vector<Relation> relations{};
    Index effects{};
    bool related{};
    [[nodiscard]] Relation relation(Index a,Index b) const;
};

struct Analyses {
    llvm::AAResults& aliases;
    llvm::AssumptionCache& assumptions;
    const llvm::DominatorTree& dominators;
};

[[nodiscard]] Unit lower(std::vector<const llvm::BasicBlock*> blocks,std::vector<Tick> leave,
                         const Callees& callees);
// Asks alias analysis about every pair. Leaves related false if there are
// too many pairs, and the caller must then keep today's memory order.
void relate(Unit& unit,const Analyses& analyses);
// Finds how far each item may rise through the branches of its trace.
void speculate(Unit& unit,const Analyses& analyses);

enum class Memory : std::uint8_t { today, proved, same_only, ignored };

struct Release {
    const char* name{};
    Memory memory{Memory::today};
    bool known_calls{};
    bool unknown_calls{};
    bool notes{};
    bool branches{};
    // Stop a trace at a block with another way in, so nothing is copied.
    bool without_copies{};
    bool every_exit{};
    bool unlimited{};
    bool frozen_peak{};
    // Assume every load address in the trace is valid.
    bool valid_loads{};
    // A ceiling assumes something nobody proved.
    bool ceiling{};
    // Restrict the release to one item, or remove one item's work.
    Index only{none};
    Index removed{none};
};

[[nodiscard]] Graph build(const Unit& unit,const Release& release,stx_priroda::Architecture arch);
[[nodiscard]] stx_priroda::Tape tape(const Unit& unit);
// The same tape in another order, for a check by the encoder.
[[nodiscard]] stx_priroda::Tape reordered(const stx_priroda::Tape& source,std::span<const Index> order);
[[nodiscard]] bool released(const Item& item,Index position,const Release& release);
} // namespace stx_fences
