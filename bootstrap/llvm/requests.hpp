#pragma once

#include "folds.hpp"
#include "lives.hpp"
#include "proofs.hpp"
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/STLFunctionalExtras.h>
#include <llvm/Analysis/MemoryLocation.h>
#include <llvm/IR/Instructions.h>
#include <llvm/Support/raw_ostream.h>
#include <array>
#include <optional>
#include <vector>

namespace llvm {
class Loop;
class LoopInfo;
}

namespace stx_boot {
// A load is a request for the thing its address names. The request can be
// sent as soon as the address is known, its birth, and not only when the
// value is wanted. STX_REQUESTS=study measures, for every simple load, where
// its address comes from and how far above the load it is known. With
// STX_REQUESTS=on each load whose address is known earlier moves up to the
// earliest point that is legal and inside the safe lead (docs/requests.md).
//
// Where an address comes from:
//   computed: from position alone, arguments, constants, globals, frame
//             slots and arithmetic on them, induction variables included.
//   carried:  from the result of an earlier load or call, known at least a
//             few instructions before the load.
//   enclosed: from the result of a load or call that arrives just before.
enum class Origin : unsigned { computed, carried, enclosed, count };

// Why the walk up from a load stopped. Structural walks stop only at the
// first four.
enum class Stop : unsigned {
    birth,      // The address, or something it is made from, is produced here.
    entry,      // The function's first instruction.
    loop,       // The head of the load's loop, or an inner loop on the way.
    length,     // The walk's own limit on instructions or blocks.
    unequal,    // The block above can run without the load's block: rule 11.
    repeats,    // The block above can run again before the load's block does: rule 11.
    handler,    // An exception handler, or a jump that is not a branch.
    store,      // A store that may write what the load reads.
    call,       // A call or other effect that may write it.
    unsafe,     // Something that may not return, with no proof the load cannot fault above it.
    ordered,    // A volatile or atomic access, or a fence.
    wide,       // Too many blocks between the two places to check.
    cache,      // The safe lead: too many cache lines between, or a call of unknown size.
    registers,  // Holding the value would not fit the registers.
    count
};

struct Requests {
    static constexpr std::size_t octaves=12U;
    using Octaves=std::array<Cost,octaves>;
    Cost loads{};
    Cost weight{};
    // Per origin: loads, their weight, and the lead by octave, in emitted
    // instructions: 0, 1, 2-3, 4-7, ..., 1024 and more.
    std::array<Cost,static_cast<std::size_t>(Origin::count)> by_origin{};
    std::array<Cost,static_cast<std::size_t>(Origin::count)> by_origin_weight{};
    std::array<Octaves,static_cast<std::size_t>(Origin::count)> lead{};
    std::array<Octaves,static_cast<std::size_t>(Origin::count)> lead_weight{};
    std::array<Octaves,static_cast<std::size_t>(Origin::count)> legal{};
    std::array<Octaves,static_cast<std::size_t>(Origin::count)> legal_weight{};
    // Where the legal walk stopped, and the lead it left unused there.
    std::array<Cost,static_cast<std::size_t>(Stop::count)> stops{};
    std::array<Cost,static_cast<std::size_t>(Stop::count)> stops_weight{};
    std::array<Cost,static_cast<std::size_t>(Stop::count)> blocked_weight{};
    // Between birth and load, on the instructions that always run between.
    Cost calls{};
    Cost calls_cleared{};
    Cost stores{};
    Cost stores_cleared{};
    Cost branches{};
    Cost branches_unequal{};
    // Legal leads that cross a block boundary or a call, the only ones the
    // later schedulers do not undo.
    Cost lasting{};
    Cost lasting_weight{};
    // What the operator did.
    Cost moved{};
    Cost moved_weight{};
    Cost moved_blocks{};
    Cost moved_calls{};
    Cost moved_carried{};
    Cost moved_lead{};
    Cost speculated{};
    // Lasting leads not made because a reader needs the value in a fixed
    // register.
    Cost fixed{};
    // Moves within one stretch between calls, left to the schedulers.
    Cost local{};
    Cost unknown_lives{};
};

// The largest upper cost of a call in ticks, if one is known.
using CallBound=llvm::function_ref<std::optional<Cost>(const llvm::CallBase&)>;

class Requester final {
public:
    // The first number of the platform: the distinct 64-byte lines an
    // announced value may sit behind, set at the smallest L1 data cache of
    // the platform (docs/requests.md).
    static constexpr Cost line_budget=512U;
    static constexpr Cost line_bytes=64U;
    // Registers a call preserves on Arm64: x19 to x28, and d8 to d15 for
    // values of 64 bits or less.
    static constexpr Index integer_preserved=10U;
    static constexpr Index vector_preserved=8U;

    // moving: move the loads, otherwise measure only. table: one line per
    // load to this stream, or none.
    void run(llvm::Function& function,Proofs& proofs,Lives& lives,const Folds& folds,CallBound bound,
             bool moving,llvm::raw_ostream* table,Requests& totals);
private:
    static constexpr Cost step_limit=1024U;
    static constexpr Cost block_limit=64U;
    static constexpr std::size_t between_limit=32U;
    static constexpr Cost few=4U;

    // Where a walk ended. place is the instruction the load would go before,
    // and blocks the number of blocks it would go up.
    struct Walk {
        Stop stop{Stop::length};
        Cost lead{};
        Cost blocks{};
        // The blocks gone up when the place was last set.
        Cost placed{};
        Cost calls_passed{};
        Cost calls_cleared{};
        Cost stores_passed{};
        Cost stores_cleared{};
        Cost unequal{};
        Cost lines{};
        // The most values of the load's bank live where it would be held.
        Cost peak{};
        // Blocks off the dominator path that control may pass between the
        // new place and the old, and the calls in them.
        Cost between{};
        Cost side_calls{};
        bool through_call{};
        bool speculative{};
        llvm::Instruction* place{};
    };

    // Borrowed for one run.
    Proofs* proofs_{};
    const Lives* lives_{};
    const Folds* folds_{};
    llvm::AAResults* aliases_{};
    const llvm::DominatorTree* dominators_{};
    const llvm::PostDominatorTree* followers_{};
    const llvm::LoopInfo* loops_{};
    std::optional<CallBound> bound_{};

    // Values live just before each instruction of the function as it came,
    // with what committed moves add. Looked up by address, never iterated.
    llvm::DenseMap<const llvm::Instruction*,stx_priroda::Pressure> pressure_{};
    // Values live across each call, and the most across any call.
    llvm::DenseMap<const llvm::Instruction*,stx_priroda::Pressure> across_{};
    stx_priroda::Pressure most_across_{};
    // Places a committed move already holds a value over. Membership only.
    llvm::DenseSet<const llvm::Instruction*> staged_{};

    // The address and what it is made of, while walking. Membership only.
    llvm::DenseSet<const llvm::Value*> needs_{};
    std::vector<llvm::Instruction*> carried_{};
    std::vector<const llvm::BasicBlock*> between_{};
    llvm::DenseSet<const llvm::BasicBlock*> seen_{};
    std::vector<llvm::LoadInst*> loads_{};
    std::vector<const llvm::Value*> stack_{};
    llvm::DenseSet<const llvm::Value*> visited_{};
    // Where the value of the walked load would be held, and the calls it
    // would be held across.
    std::vector<const llvm::Instruction*> held_{};
    std::vector<const llvm::Instruction*> crossed_{};

    void prepare(llvm::Function& function,Lives& lives);
    [[nodiscard]] bool from_content(const llvm::Value& address);
    void need(const llvm::Instruction& op);
    // Walks up from the load. legal adds every check a move needs.
    [[nodiscard]] Walk walk(llvm::LoadInst& load,bool legal);
    [[nodiscard]] std::optional<Stop> passes(const llvm::LoadInst& load,const llvm::MemoryLocation& where,
                                             const llvm::Instruction& op,Walk& state,bool legal);
    [[nodiscard]] std::optional<Stop> step(const llvm::LoadInst& load,const llvm::MemoryLocation& where,
                                           const llvm::BasicBlock& from,const llvm::BasicBlock& to,Walk& state);
    [[nodiscard]] bool repeats(const llvm::BasicBlock& home,const llvm::BasicBlock& to);
    [[nodiscard]] std::optional<Stop> hold_over(const llvm::LoadInst& load,const llvm::Instruction& op,Walk& state);
    [[nodiscard]] Cost lines_of(const llvm::Instruction& op) const;
    void commit(llvm::LoadInst& load,const Walk& state);
};
void print(llvm::raw_ostream& out,const Requests& data);
} // namespace stx_boot
