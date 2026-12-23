#include "registers.hpp"
#include "ready_bridge.hpp"
// LLVM's private allocator headers, from llvm/lib/CodeGen. The components
// compile with the include path of MachineScheduler.cpp, which has them.
#include "AllocationOrder.h"
#include "RegAllocBase.h"
#include "SplitKit.h"
#include <llvm/ADT/ArrayRef.h>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/CodeGen/CalcSpillWeights.h>
#include <llvm/CodeGen/LiveDebugVariables.h>
#include <llvm/CodeGen/LiveInterval.h>
#include <llvm/CodeGen/LiveIntervalUnion.h>
#include <llvm/CodeGen/LiveIntervals.h>
#include <llvm/CodeGen/LiveRangeEdit.h>
#include <llvm/CodeGen/LiveRegMatrix.h>
#include <llvm/CodeGen/LiveStacks.h>
#include <llvm/CodeGen/MachineBasicBlock.h>
#include <llvm/CodeGen/MachineBlockFrequencyInfo.h>
#include <llvm/CodeGen/MachineBranchProbabilityInfo.h>
#include <llvm/CodeGen/MachineDomTreeUpdater.h>
#include <llvm/CodeGen/MachineDominators.h>
#include <llvm/CodeGen/MachineInstrBuilder.h>
#include <llvm/CodeGen/MachineFrameInfo.h>
#include <llvm/CodeGen/MachineMemOperand.h>
#include <llvm/CodeGen/PseudoSourceValue.h>
#include <llvm/CodeGen/TargetInstrInfo.h>
#include <llvm/CodeGen/MachineFunction.h>
#include <llvm/CodeGen/MachineFunctionPass.h>
#include <llvm/CodeGen/MachineInstr.h>
#include <llvm/CodeGen/MachineLoopInfo.h>
#include <llvm/CodeGen/MachineRegisterInfo.h>
#include <llvm/CodeGen/Passes.h>
#include <llvm/CodeGen/SlotIndexes.h>
#include <llvm/CodeGen/Spiller.h>
#include <llvm/CodeGen/TargetRegisterInfo.h>
#include <llvm/CodeGen/TargetSubtargetInfo.h>
#include <llvm/CodeGen/VirtRegMap.h>
#include <llvm/InitializePasses.h>
#include <llvm/Pass.h>
#include <llvm/PassInfo.h>
#include <llvm/PassRegistry.h>
#include <llvm/Support/ErrorHandling.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Triple.h>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <queue>
#include <string>
#include <string_view>
#include <vector>

namespace stx_llvm {
namespace {
using llvm::LiveInterval;
using llvm::LiveRegMatrix;
using llvm::MachineBasicBlock;
using llvm::MachineInstr;
using llvm::MCRegister;
using llvm::Register;
using llvm::SlotIndex;

// More virtual registers than this and the function stays greedy's, which
// bounds the work of one function.
constexpr unsigned most_values=65536U;

// Which allocator STX_REGISTERS asks for: own, the first version in line
// order, or loops, the second, bottom-up by loops (docs/registers.md).
enum class Mode { off, own, loops };
[[nodiscard]] Mode read_mode() {
    const char* raw=std::getenv("STX_REGISTERS");
    if (!raw) return Mode::off;
    const std::string_view mode(raw);
    if (mode.empty()) return Mode::off;
    if (mode=="own") return Mode::own;
    if (mode=="loops") return Mode::loops;
    llvm::report_fatal_error("unknown STX_REGISTERS: own or loops");
}
[[nodiscard]] Mode mode() {
    static const Mode chosen=read_mode();
    return chosen;
}
[[nodiscard]] bool by_loops() {
    return mode()==Mode::loops;
}
// Study switch: STX_REGISTERS_ORDER=line keeps line order inside a tile.
[[nodiscard]] bool read_by_weight() {
    const char* raw=std::getenv("STX_REGISTERS_ORDER");
    const std::string_view order(raw?raw:"");
    if (order.empty() || order=="weight") return true;
    if (order=="line") return false;
    llvm::report_fatal_error("unknown STX_REGISTERS_ORDER: weight or line");
}
bool by_weight() {
    static const bool chosen=by_loops() && read_by_weight();
    return chosen;
}

[[nodiscard]] bool flag(const char* name) {
    const char* raw=std::getenv(name);
    return raw && *raw;
}

[[nodiscard]] bool counting() {
    static const bool wanted=flag("STX_REGISTERS_STATS");
    return wanted;
}

// Study only: STX_REGISTERS_TRACE names one function whose decisions are
// written to standard error.
[[nodiscard]] std::string_view traced() {
    static const char* const raw=std::getenv("STX_REGISTERS_TRACE");
    return raw?std::string_view(raw):std::string_view();
}
thread_local bool tracing=false;

// Study only, off by default: STX_REGISTERS_REGION splits values around
// loops (hot_loop, quiet_loop, carve). On the twelve Clang files it moved
// the weighted reloads from 21,616 to 21,160 and the weighted spills from
// 7,378 to 8,619 (greedy: 9,261 and 2,685), so it is not the default.
[[nodiscard]] bool region_split() {
    static const bool on=flag("STX_REGISTERS_REGION");
    return on;
}

[[nodiscard]] bool verifying() {
    static const bool wanted=flag("STX_REGISTERS_VERIFY");
    return wanted;
}

// Counts for one compiler run, printed at the end of each module when
// STX_REGISTERS_STATS is set.
struct Totals {
    std::uint64_t functions{};
    std::uint64_t handled{};
    std::uint64_t left_assembly{};
    std::uint64_t left_class{};
    std::uint64_t left_size{};
    std::uint64_t abandoned{};
    // Instructions an abandoned function kept from Priroda's spills and
    // splits, net of the copies merged away before.
    std::int64_t abandoned_added{};
    std::uint64_t abandoned_merged{};
    std::uint64_t taken{};
    std::uint64_t preferred{};
    std::uint64_t merged{};
    std::uint64_t refused_value{};
    std::uint64_t refused_class{};
    std::uint64_t refused_lanes{};
    std::uint64_t evicted{};
    std::uint64_t moved{};
    std::uint64_t split{};
    std::uint64_t spilled{};
    std::uint64_t recolored{};
    std::uint64_t carved{};
    std::uint64_t regions{};
    std::uint64_t overran{};
    // The second version, by loops.
    std::uint64_t left_lanes{};
    std::uint64_t tiles{};
    std::uint64_t flattened{};
    std::uint64_t edges_split{};
    std::uint64_t entry_unsplit{};
    std::uint64_t pieces{};
    std::uint64_t through{};
    std::uint64_t edge_copies{};
    std::uint64_t inside{};
    std::uint64_t held{};
    std::uint64_t entry_needs{};
    std::uint64_t exit_needs{};
    std::uint64_t tile_spills{};
    std::uint64_t tile_reloads{};
    std::uint64_t memory{};
    std::uint64_t absorbed{};
};
thread_local Totals totals{};

// Which function greedy must leave alone. The pass runs on a function
// immediately before greedy does, so one record suffices. Only identity is
// compared; no address orders anything.
struct Owner {
    const llvm::MachineRegisterInfo* registers{};
    bool handled{};
    bool abandoned{};
    bool loops{};
};
thread_local Owner owner{};

[[nodiscard]] std::uint64_t saturating_sum(const std::uint64_t a,const std::uint64_t b) noexcept {
    const std::uint64_t most=std::numeric_limits<std::uint64_t>::max();
    if (a>most-b) return most;
    return a+b;
}

// How far ahead a value is next read, in instructions along the line, and
// the estimated visits of the block that reads it. Absent reads are as far
// as can be.
struct Distance {
    std::int64_t instructions{std::numeric_limits<std::int64_t>::max()};
    std::uint64_t visits{};
};

// a is read later than b, so a gives its register up first. Equal distance:
// the read in the colder block is further, which is a priority only.
[[nodiscard]] bool further(const Distance& a,const Distance& b) noexcept {
    if (a.instructions!=b.instructions) return a.instructions>b.instructions;
    return a.visits<b.visits;
}

// How the value that gives its register up is chosen. distance: the one
// read furthest ahead. count: the one whose giving up writes the fewest
// instructions, then the one read furthest ahead. visits, the default: the
// same count with each instruction weighted by its block's estimated
// visits, a priority only (rule 7). STX_REGISTERS_EVICT picks one for a
// study (docs/registers.md).
enum class Evict { distance, count, visits };
[[nodiscard]] Evict read_eviction() {
    const char* raw=std::getenv("STX_REGISTERS_EVICT");
    const std::string_view mode(raw?raw:"");
    if (mode.empty() || mode=="visits") return Evict::visits;
    if (mode=="count") return Evict::count;
    if (mode=="distance") return Evict::distance;
    if (mode=="visits") return Evict::visits;
    llvm::report_fatal_error("unknown STX_REGISTERS_EVICT: count, visits or distance");
}
[[nodiscard]] Evict eviction() {
    static const Evict chosen=read_eviction();
    return chosen;
}

// What giving a register up costs and how far ahead the value is read.
struct Price {
    std::uint64_t instructions{};
    Distance distance{};
};

// a gives its register up before b.
[[nodiscard]] bool sooner(const Price& a,const Price& b) noexcept {
    if (eviction()!=Evict::distance && a.instructions!=b.instructions) return a.instructions<b.instructions;
    return further(a.distance,b.distance);
}

struct Window {
    SlotIndex first{};
    SlotIndex last{};
};

[[nodiscard]] std::int64_t gap(const SlotIndex from,const SlotIndex to) {
    return static_cast<std::int64_t>(from.getApproxInstrDistance(to));
}

// A queued value, by where its interval begins on the line, then by
// register number. An interval emptied while queued comes out first and is
// dropped.
struct Waiting {
    SlotIndex start{};
    unsigned reg{};
    bool empty{};
    // By loops: LLVM's spill weight, uses weighted by frequency over size.
    float weight{};
};
[[nodiscard]] bool by_weight();
struct Later {
    [[nodiscard]] bool operator()(const Waiting& a,const Waiting& b) const {
        if (a.empty!=b.empty) return b.empty;
        // By loops, inside a tile the heaviest value is taken first.
        if (by_weight() && !a.empty && a.weight!=b.weight) return a.weight<b.weight;
        if (!a.empty && a.start!=b.start) return b.start<a.start;
        return a.reg>b.reg;
    }
};

enum class Stage : unsigned char { fresh, divided };
enum class Refusal { none, assembly, no_class, size, lanes };

// A tile of the second version: a loop of MachineLoopInfo, or the function
// body (loop absent). Tiles are kept innermost first, children before their
// parents, with the root last. enter and last number the tile tree in
// preorder: a tile holds every tile numbered from its enter to its last.
struct Tile {
    llvm::MachineLoop* loop{};
    unsigned parent{};
    unsigned enter{};
    unsigned last{};
};

// No tile owns the register yet, or it is a register the walk never takes.
constexpr unsigned unowned=std::numeric_limits<unsigned>::max();

// An unassigned copy partner, which a register free over its whole interval
// lets keep the same register, so the copy vanishes.
struct Ahead {
    Register reg{};
    std::uint64_t weight{};
};

// Counts of one function, for the STX-LOOPS line.
struct Local {
    std::uint64_t tiles{};
    std::uint64_t flattened{};
    std::uint64_t edges_split{};
    std::uint64_t entry_unsplit{};
    std::uint64_t pieces{};
    std::uint64_t through{};
    std::uint64_t edge_copies{};
    std::uint64_t inside{};
    std::uint64_t held{};
    std::uint64_t tile_spills{};
    std::uint64_t tile_reloads{};
    std::uint64_t absorbed{};
};
enum class Kind { assign, gave_up, failed };

struct Picked {
    Kind kind{Kind::failed};
    MCRegister reg{};
};

struct Partner {
    MCRegister reg{};
    std::uint64_t weight{};
};

struct Candidate {
    MCRegister reg{};
    Price price{};
    llvm::SmallVector<Register,8> blocking{};
};

struct Moved {
    Register reg{};
    MCRegister from{};
};

[[nodiscard]] bool holds(const llvm::SmallVectorImpl<Register>& list,const Register reg) {
    for (const Register item : list) {
        if (item==reg) return true;
    }
    return false;
}

class Assignment final : public llvm::MachineFunctionPass,
                         private llvm::RegAllocBase,
                         private llvm::LiveRangeEdit::Delegate {
public:
    static char ID;
    Assignment();
    Assignment(const Assignment&)=delete;
    Assignment& operator=(const Assignment&)=delete;

    [[nodiscard]] llvm::StringRef getPassName() const override { return "Priroda register assignment"; }
    void getAnalysisUsage(llvm::AnalysisUsage& usage) const override;
    bool runOnMachineFunction(llvm::MachineFunction& function) override;
    bool doFinalization(llvm::Module& module) override;
    void releaseMemory() override;
    [[nodiscard]] llvm::MachineFunctionProperties getRequiredProperties() const override {
        return llvm::MachineFunctionProperties().setNoPHIs();
    }
    [[nodiscard]] llvm::MachineFunctionProperties getClearedProperties() const override {
        return llvm::MachineFunctionProperties().setIsSSA();
    }

private:
    // RegAllocBase. The driver is allocate(), not allocatePhysRegs(), so a
    // failure abandons the function instead of reporting an error.
    llvm::Spiller& spiller() override { return *spiller_; }
    void enqueueImpl(const LiveInterval* interval) override;
    const LiveInterval* dequeue() override;
    MCRegister selectOrSplit(const LiveInterval& value,llvm::SmallVectorImpl<Register>& made) override;

    // LiveRangeEdit's delegate, as basic and greedy answer it.
    bool LRE_CanEraseVirtReg(Register reg) override;
    void LRE_WillShrinkVirtReg(Register reg) override;
    void LRE_DidCloneVirtReg(Register made,Register from) override;
    void restore_shrunk();

    [[nodiscard]] Refusal refusal(const llvm::MachineFunction& function) const;
    void merge_copies(llvm::MachineFunction& function);
    [[nodiscard]] bool same_value(const MachineInstr& copy,const LiveInterval& into,const LiveInterval& from) const;
    void measure_loops(const llvm::MachineFunction& function);
    [[nodiscard]] bool allocate();
    void requeue(const llvm::SmallVectorImpl<Register>& made);
    void abandon(const llvm::MachineFunction& function,std::size_t before,std::uint64_t merged);
    [[nodiscard]] Picked choose(const LiveInterval& value,llvm::SmallVectorImpl<Register>& made);
    [[nodiscard]] std::uint64_t partner_weight(MCRegister physical) const;
    void find_partners(Register reg);
    [[nodiscard]] Distance next_use(Register reg,SlotIndex point) const;
    [[nodiscard]] std::uint64_t cost(Register reg,MCRegister taken,SlotIndex point);
    [[nodiscard]] const llvm::MachineLoop* quiet_loop(Register reg,SlotIndex point) const;
    [[nodiscard]] std::uint64_t visits(const MachineBasicBlock* block) const;
    [[nodiscard]] bool carve(Register reg,const llvm::MachineLoop& loop,llvm::SmallVectorImpl<Register>& made,bool inside_keeps);
    [[nodiscard]] const llvm::MachineLoop* hot_loop(Register reg) const;
    [[nodiscard]] const llvm::MachineLoop* home(Register reg) const;
    [[nodiscard]] unsigned depth(Register reg) const;
    [[nodiscard]] bool fits_region(const LiveInterval& interval,const llvm::MachineLoop& loop) const;
    void collect(const LiveInterval& value,MCRegister physical,llvm::SmallVectorImpl<Register>& blocking,bool& spillable);
    void give_up(Register reg,llvm::SmallVectorImpl<Register>& made,MCRegister taken,SlotIndex point);
    [[nodiscard]] bool split(Register reg,llvm::SmallVectorImpl<Register>& made);
    [[nodiscard]] MCRegister recolor(const LiveInterval& value);
    [[nodiscard]] Stage stage(Register reg) const;
    void set_stage(Register reg,Stage value);

    // The second version, by loops (docs/registers.md).
    [[nodiscard]] bool build_tiles();
    [[nodiscard]] bool can_prepare(const llvm::MachineLoop& loop) const;
    [[nodiscard]] Refusal tile_refusal() const;
    [[nodiscard]] bool prepare_edges();
    void map_blocks();
    [[nodiscard]] unsigned tile_of(const MachineBasicBlock* block) const;
    [[nodiscard]] bool holds_tile(unsigned outer,unsigned inner) const;
    [[nodiscard]] bool in_tile(const MachineBasicBlock* block,unsigned tile) const;
    void make_pieces(unsigned tile);
    void split_value(Register reg,unsigned tile,bool used,const llvm::SmallVectorImpl<MachineBasicBlock*>& entering,
                     const llvm::SmallVectorImpl<MachineBasicBlock*>& exits,const llvm::SmallVectorImpl<Register>& absorbed);
    [[nodiscard]] bool is_through(Register reg) const;
    void settle(Register reg,unsigned tile,llvm::SmallVectorImpl<Register>& made);
    [[nodiscard]] unsigned owner_of(Register reg) const;
    void set_owner(Register reg,unsigned tile);
    [[nodiscard]] bool allocate_tile(unsigned tile);
    [[nodiscard]] bool rather_memory(const LiveInterval& value) const;
    [[nodiscard]] bool rematerializable(const LiveInterval& value) const;
    void summarize(unsigned tile);
    void check_inside();
    void line_counts(const llvm::MachineFunction& function,bool lanes) const;

    llvm::MachineFunction* function_{};
    llvm::MachineLoopInfo* loops_{};
    llvm::MachineBlockFrequencyInfo* frequencies_{};
    llvm::LiveDebugVariables* debug_{};
    std::unique_ptr<llvm::VirtRegAuxInfo> aux_{};
    std::unique_ptr<llvm::Spiller> spiller_{};
    std::unique_ptr<llvm::SplitAnalysis> analysis_{};
    std::unique_ptr<llvm::SplitEditor> editor_{};
    std::priority_queue<Waiting,std::vector<Waiting>,Later> queue_{};
    std::vector<Stage> stages_{};
    // The loop a value was split to live inside, which it is never split
    // around again; looked up by register, never iterated.
    std::vector<const llvm::MachineLoop*> homes_{};
    // How many region splits made the value, from the value it began as;
    // at most four, which bounds the walk.
    std::vector<unsigned char> depths_{};
    std::vector<Partner> partners_{};
    llvm::DenseMap<const llvm::MachineLoop*,Window> windows_{};
    Window line_{};

    // The second version. tiles_ innermost first, root last; tile_by_loop_
    // is looked up, never iterated; block_tile_ by block number; owners_ by
    // virtual register index.
    std::vector<Tile> tiles_{};
    llvm::DenseMap<const llvm::MachineLoop*,unsigned> tile_by_loop_{};
    std::vector<unsigned> block_tile_{};
    std::vector<unsigned> owners_{};
    // Through-pieces, by virtual register index.
    std::vector<unsigned char> through_{};
    std::vector<Ahead> ahead_{};
    std::vector<Moved> shrunk_{};
    unsigned current_{unowned};
    Local local_{};
    llvm::MachineBranchProbabilityInfo* probabilities_{};
    llvm::MachineDominatorTree* dominators_{};
};

char Assignment::ID=0;

void* register_assignment(llvm::PassRegistry& registry) {
    llvm::initializeLiveDebugVariablesWrapperLegacyPass(registry);
    llvm::initializeSlotIndexesWrapperPassPass(registry);
    llvm::initializeLiveIntervalsWrapperPassPass(registry);
    llvm::initializeLiveStacksWrapperLegacyPass(registry);
    llvm::initializeMachineDominatorTreeWrapperPassPass(registry);
    llvm::initializeMachineLoopInfoWrapperPassPass(registry);
    llvm::initializeMachineBlockFrequencyInfoWrapperPassPass(registry);
    llvm::initializeVirtRegMapWrapperLegacyPass(registry);
    llvm::initializeLiveRegMatrixWrapperLegacyPass(registry);
    llvm::initializeMachineBranchProbabilityInfoWrapperPassPass(registry);
    llvm::PassInfo* info=new llvm::PassInfo("Priroda register assignment","priroda-regalloc",&Assignment::ID,
                                            llvm::PassInfo::NormalCtor_t(llvm::callDefaultCtor<Assignment>),false,false);
    registry.registerPass(*info,true);
    return info;
}

void initialize_assignment() {
    static void* const done=register_assignment(*llvm::PassRegistry::getPassRegistry());
    (void)done;
}

Assignment::Assignment() : llvm::MachineFunctionPass(ID) {
    initialize_assignment();
}

void Assignment::getAnalysisUsage(llvm::AnalysisUsage& usage) const {
    // By loops the pass splits edges, so it keeps only what it updates.
    if (by_loops()) usage.addRequired<llvm::MachineBranchProbabilityInfoWrapperPass>();
    else usage.setPreservesCFG();
    usage.addRequired<llvm::MachineBlockFrequencyInfoWrapperPass>();
    usage.addPreserved<llvm::MachineBlockFrequencyInfoWrapperPass>();
    usage.addRequired<llvm::LiveIntervalsWrapperPass>();
    usage.addPreserved<llvm::LiveIntervalsWrapperPass>();
    usage.addRequired<llvm::SlotIndexesWrapperPass>();
    usage.addPreserved<llvm::SlotIndexesWrapperPass>();
    usage.addRequired<llvm::LiveDebugVariablesWrapperLegacy>();
    usage.addPreserved<llvm::LiveDebugVariablesWrapperLegacy>();
    usage.addRequired<llvm::LiveStacksWrapperLegacy>();
    usage.addPreserved<llvm::LiveStacksWrapperLegacy>();
    usage.addRequired<llvm::MachineDominatorTreeWrapperPass>();
    usage.addPreserved<llvm::MachineDominatorTreeWrapperPass>();
    usage.addRequired<llvm::MachineLoopInfoWrapperPass>();
    usage.addPreserved<llvm::MachineLoopInfoWrapperPass>();
    usage.addRequired<llvm::VirtRegMapWrapperLegacy>();
    usage.addPreserved<llvm::VirtRegMapWrapperLegacy>();
    usage.addRequired<llvm::LiveRegMatrixWrapperLegacy>();
    usage.addPreserved<llvm::LiveRegMatrixWrapperLegacy>();
    llvm::MachineFunctionPass::getAnalysisUsage(usage);
}

void Assignment::releaseMemory() {
    editor_.reset();
    analysis_.reset();
    spiller_.reset();
    aux_.reset();
    windows_.clear();
    partners_.clear();
    stages_.clear();
    homes_.clear();
    depths_.clear();
    tiles_.clear();
    tile_by_loop_.clear();
    block_tile_.clear();
    owners_.clear();
    through_.clear();
    ahead_.clear();
    shrunk_.clear();
    current_=unowned;
    while (!queue_.empty()) queue_.pop();
}

Stage Assignment::stage(const Register reg) const {
    const unsigned at=reg.virtRegIndex();
    if (at>=stages_.size()) return Stage::fresh;
    return stages_[at];
}

void Assignment::set_stage(const Register reg,const Stage value) {
    const unsigned at=reg.virtRegIndex();
    if (at>=stages_.size()) stages_.resize(at+1U,Stage::fresh);
    stages_[at]=value;
}

bool Assignment::LRE_CanEraseVirtReg(const Register reg) {
    LiveInterval& interval=(*LIS).getInterval(reg);
    if ((*VRM).hasPhys(reg)) {
        (*Matrix).unassign(interval);
        aboutToRemoveInterval(interval);
        return true;
    }
    // Queued: cleared here, dropped when it comes out of the queue.
    interval.clear();
    return false;
}

void Assignment::LRE_WillShrinkVirtReg(const Register reg) {
    if (!(*VRM).hasPhys(reg)) return;
    LiveInterval& interval=(*LIS).getInterval(reg);
    // By loops a solved tile's value is never taken again: it shrinks
    // because a parent's spill removed a copy it fed, keeps its register
    // over the smaller interval, and gets it back once the edit is done.
    if (by_loops() && owner_of(reg)!=current_) {
        shrunk_.push_back(Moved{reg,(*VRM).getPhys(reg)});
        (*Matrix).unassign(interval);
        return;
    }
    (*Matrix).unassign(interval);
    enqueue(&interval);
}

void Assignment::restore_shrunk() {
    for (const Moved& back : shrunk_) {
        if (!(*LIS).hasInterval(back.reg) || (*MRI).reg_nodbg_empty(back.reg) || (*VRM).hasPhys(back.reg)) continue;
        LiveInterval& interval=(*LIS).getInterval(back.reg);
        if (interval.empty()) continue;
        if ((*Matrix).checkInterference(interval,back.from)!=LiveRegMatrix::IK_Free)
            llvm::report_fatal_error("Priroda: a shrunk value of a solved tile lost its register");
        (*Matrix).assign(interval,back.from);
    }
    shrunk_.clear();
}

void Assignment::LRE_DidCloneVirtReg(const Register made,const Register from) {
    set_stage(made,stage(from));
    const unsigned at=made.virtRegIndex();
    if (at>=homes_.size()) homes_.resize(at+1U,nullptr);
    homes_[at]=home(from);
    if (at>=depths_.size()) depths_.resize(at+1U,0U);
    depths_[at]=static_cast<unsigned char>(depth(from));
    if (by_loops()) {
        set_owner(made,owner_of(from));
        // A piece of a shrunk value of a solved tile keeps that register.
        for (std::size_t k=0U;k<shrunk_.size();++k) {
            if (shrunk_[k].reg!=from) continue;
            const MCRegister held=shrunk_[k].from;
            shrunk_.push_back(Moved{made,held});
            break;
        }
    }
}

void Assignment::enqueueImpl(const LiveInterval* const interval) {
    const LiveInterval& value=*interval;
    Waiting entry{};
    entry.reg=value.reg().id();
    entry.empty=value.empty();
    if (!entry.empty) entry.start=value.beginIndex();
    entry.weight=value.weight();
    queue_.push(entry);
}

const LiveInterval* Assignment::dequeue() {
    while (!queue_.empty()) {
        const Waiting top=queue_.top();
        queue_.pop();
        const Register reg(top.reg);
        if (!(*LIS).hasInterval(reg) || (*VRM).hasPhys(reg)) continue;
        const LiveInterval& interval=(*LIS).getInterval(reg);
        return &interval;
    }
    return nullptr;
}

// Only RegAllocBase's own driver would call this; allocate() calls choose.
MCRegister Assignment::selectOrSplit(const LiveInterval& value,llvm::SmallVectorImpl<Register>& made) {
    const Picked picked=choose(value,made);
    if (picked.kind==Kind::failed) return MCRegister(~0U);
    if (picked.kind==Kind::gave_up) return MCRegister();
    return picked.reg;
}

Refusal Assignment::refusal(const llvm::MachineFunction& function) const {
    if ((*MRI).getNumVirtRegs()>most_values) return Refusal::size;
    for (const MachineBasicBlock& block : function) {
        for (const MachineInstr& instruction : block) {
            if (instruction.isInlineAsm()) return Refusal::assembly;
        }
    }
    const unsigned count=(*MRI).getNumVirtRegs();
    for (unsigned k=0U;k<count;++k) {
        const Register reg=Register::index2VirtReg(k);
        if ((*MRI).reg_nodbg_empty(reg)) continue;
        const llvm::TargetRegisterClass* rc=(*MRI).getRegClassOrNull(reg);
        if (!rc || RegClassInfo.getOrder(rc).empty()) return Refusal::no_class;
    }
    return Refusal::none;
}

// Wherever both are live, into must hold the value this copy defined and
// from the value this copy read. Then one register can serve both.
bool Assignment::same_value(const MachineInstr& copy,const LiveInterval& into,const LiveInterval& from) const {
    const SlotIndex at=(*LIS).getInstructionIndex(copy);
    const llvm::VNInfo* made=into.Query(at).valueDefined();
    const llvm::VNInfo* read=from.Query(at).valueIn();
    if (!made || !read) return false;
    std::size_t i=0U;
    std::size_t j=0U;
    while (i<into.segments.size() && j<from.segments.size()) {
        const llvm::LiveRange::Segment& a=into.segments[i];
        const llvm::LiveRange::Segment& b=from.segments[j];
        if (!(b.start<a.end)) {
            ++i;
            continue;
        }
        if (!(a.start<b.end)) {
            ++j;
            continue;
        }
        if (a.valno!=made || b.valno!=read) return false;
        if (a.end<b.end) ++i;
        else ++j;
    }
    return true;
}

// Copies whose two sides hold the same value wherever both live vanish
// before any value is assigned. Visited in line order; each check reads the
// intervals as earlier merges left them.
void Assignment::merge_copies(llvm::MachineFunction& function) {
    for (MachineBasicBlock& block : function) {
        MachineBasicBlock::iterator at=block.begin();
        while (at!=block.end()) {
            MachineInstr& copy=*at;
            ++at;
            if (!copy.isFullCopy() || copy.isBundled()) continue;
            const Register into=copy.getOperand(0U).getReg();
            const Register from=copy.getOperand(1U).getReg();
            if (!into.isVirtual() || !from.isVirtual() || into==from) continue;
            if (copy.getOperand(1U).isUndef()) continue;
            if (!(*LIS).hasInterval(into) || !(*LIS).hasInterval(from)) continue;
            const LiveInterval& a=(*LIS).getInterval(into);
            const LiveInterval& b=(*LIS).getInterval(from);
            if (a.hasSubRanges() || b.hasSubRanges()) {
                ++totals.refused_lanes;
                continue;
            }
            if (!same_value(copy,a,b)) {
                ++totals.refused_value;
                continue;
            }
            if (!(*MRI).constrainRegClass(from,(*MRI).getRegClass(into))) {
                ++totals.refused_class;
                continue;
            }
            (*LIS).RemoveMachineInstrFromMaps(copy);
            copy.eraseFromParent();
            (*LIS).removeInterval(into);
            (*LIS).removeInterval(from);
            (*MRI).replaceRegWith(into,from);
            (*MRI).clearKillFlags(from);
            bool apart=false;
            LiveInterval& joined=(*LIS).createAndComputeVirtRegInterval(from,apart);
            if (apart) {
                llvm::SmallVector<LiveInterval*,4> pieces{};
                (*LIS).splitSeparateComponents(joined,pieces);
            }
            ++totals.merged;
        }
    }
}

void Assignment::measure_loops(const llvm::MachineFunction& function) {
    windows_.clear();
    line_.first=(*LIS).getMBBStartIdx(&function.front());
    line_.last=(*LIS).getMBBEndIdx(&function.back());
    std::vector<const llvm::MachineLoop*> pending{};
    for (const llvm::MachineLoop* loop : *loops_) pending.push_back(loop);
    while (!pending.empty()) {
        const llvm::MachineLoop* loop=pending.back();
        pending.pop_back();
        Window window{};
        bool first=true;
        for (const MachineBasicBlock* block : (*loop).blocks()) {
            const SlotIndex start=(*LIS).getMBBStartIdx(block);
            const SlotIndex end=(*LIS).getMBBEndIdx(block);
            if (first || start<window.first) window.first=start;
            if (first || window.last<end) window.last=end;
            first=false;
        }
        windows_[loop]=window;
        for (const llvm::MachineLoop* inner : (*loop).getSubLoops()) pending.push_back(inner);
    }
}

// At most this many unassigned partners are looked at per value, the first
// ones in operand order, which bounds the work of one choice.
constexpr std::size_t most_ahead=8U;
// And at most this many instructions of each, for its own partners.
constexpr std::size_t most_second=64U;

void Assignment::find_partners(const Register reg) {
    partners_.clear();
    ahead_.clear();
    for (const MachineInstr& copy : (*MRI).reg_nodbg_instructions(reg)) {
        if (!copy.isFullCopy()) continue;
        const Register into=copy.getOperand(0U).getReg();
        const Register from=copy.getOperand(1U).getReg();
        if (into==from) continue;
        const Register other=into==reg?from:into;
        const std::uint64_t visits=(*frequencies_).getBlockFreq(copy.getParent()).getFrequency();
        MCRegister physical{};
        if (other.isPhysical()) physical=other.asMCReg();
        else if ((*VRM).hasPhys(other)) physical=(*VRM).getPhys(other);
        else {
            // By loops: a partner not yet assigned, such as the
            // through-piece of a value outside a loop.
            if (!by_loops() || !(*LIS).hasInterval(other) || (*LIS).getInterval(other).empty()) continue;
            bool known=false;
            for (Ahead& partner : ahead_) {
                if (partner.reg!=other) continue;
                partner.weight=saturating_sum(partner.weight,visits);
                known=true;
            }
            if (!known && ahead_.size()<most_ahead) ahead_.push_back(Ahead{other,visits});
            // Its own assigned partners, one step further: the pieces of
            // the same value in sibling tiles already solved. Taking their
            // register lets the parent's piece match every child at once.
            std::size_t looked=0U;
            for (const MachineInstr& next : (*MRI).reg_nodbg_instructions(other)) {
                if (looked>=most_second) break;
                ++looked;
                if (!next.isFullCopy()) continue;
                const Register a=next.getOperand(0U).getReg();
                const Register b=next.getOperand(1U).getReg();
                const Register far=a==other?b:a;
                if (far==reg || far==other) continue;
                MCRegister held{};
                if (far.isPhysical()) held=far.asMCReg();
                else if ((*VRM).hasPhys(far)) held=(*VRM).getPhys(far);
                else continue;
                const std::uint64_t far_visits=(*frequencies_).getBlockFreq(next.getParent()).getFrequency();
                bool counted=false;
                for (Partner& partner : partners_) {
                    if (partner.reg!=held) continue;
                    partner.weight=saturating_sum(partner.weight,far_visits);
                    counted=true;
                }
                if (!counted) partners_.push_back(Partner{held,far_visits});
            }
            continue;
        }
        bool found=false;
        for (Partner& partner : partners_) {
            if (partner.reg!=physical) continue;
            partner.weight=saturating_sum(partner.weight,visits);
            found=true;
        }
        if (!found) partners_.push_back(Partner{physical,visits});
    }
}

std::uint64_t Assignment::partner_weight(const MCRegister physical) const {
    std::uint64_t weight=0U;
    for (const Partner& partner : partners_) {
        if (partner.reg==physical) weight=saturating_sum(weight,partner.weight);
    }
    for (const Ahead& partner : ahead_) {
        const LiveInterval& interval=(*LIS).getInterval(partner.reg);
        if ((*Matrix).checkInterference(interval,physical)==LiveRegMatrix::IK_Free)
            weight=saturating_sum(weight,partner.weight);
    }
    return weight;
}

// The first read at or after the point along the line. A read earlier in
// the line is still ahead around a loop holding both, if the value is live
// into that loop's header; any other earlier read wraps the function.
Distance Assignment::next_use(const Register reg,const SlotIndex point) const {
    Distance best{};
    const SlotIndex here=point.getBaseIndex();
    const MachineBasicBlock* place=(*LIS).getMBBFromIndex(point);
    const LiveInterval& interval=(*LIS).getInterval(reg);
    for (const llvm::MachineOperand& operand : (*MRI).reg_nodbg_operands(reg)) {
        if (!operand.readsReg()) continue;
        const MachineInstr& user=*operand.getParent();
        const SlotIndex at=(*LIS).getInstructionIndex(user).getBaseIndex();
        std::int64_t instructions=0;
        if (!(at<here)) {
            instructions=gap(here,at);
        } else {
            instructions=gap(here,line_.last)+gap(line_.first,at);
            const llvm::MachineLoop* loop=(*loops_).getLoopFor(user.getParent());
            while (loop) {
                if ((*loop).contains(place) && (*LIS).isLiveInToMBB(interval,(*loop).getHeader())) {
                    const Window window=windows_.lookup(loop);
                    instructions=gap(here,window.last)+gap(window.first,at);
                    break;
                }
                loop=(*loop).getParentLoop();
            }
        }
        const Distance found{instructions,(*frequencies_).getBlockFreq(user.getParent()).getFrequency()};
        if (further(best,found)) best=found;
    }
    return best;
}

void Assignment::collect(const LiveInterval& value,const MCRegister physical,llvm::SmallVectorImpl<Register>& blocking,
                         bool& spillable) {
    for (const llvm::MCRegUnit unit : (*TRI).regunits(physical)) {
        llvm::LiveIntervalUnion::Query& query=(*Matrix).query(value,unit);
        for (const LiveInterval* other : query.interferingVRegs()) {
            const LiveInterval& interval=*other;
            if (!interval.isSpillable()) spillable=false;
            // By loops a tile gives up only its own values: a solved
            // child's are fixed, so nothing is ever put inside it.
            if (by_loops() && owner_of(interval.reg())!=current_) spillable=false;
            if (!holds(blocking,interval.reg())) blocking.push_back(interval.reg());
        }
    }
}

bool Assignment::split(const Register reg,llvm::SmallVectorImpl<Register>& made) {
    const LiveInterval& interval=(*LIS).getInterval(reg);
    (*analysis_).analyze(&interval);
    llvm::LiveRangeEdit edit(&interval,made,*function_,*LIS,VRM,this,&DeadRemats);
    (*editor_).reset(edit,llvm::SplitEditor::SM_Speed);
    const bool single=RegClassInfo.isProperSubClass((*MRI).getRegClass(reg));
    for (const llvm::SplitAnalysis::BlockInfo& block : (*analysis_).getUseBlocks()) {
        if ((*analysis_).shouldSplitSingleBlock(block,single)) (*editor_).splitSingleBlock(block);
    }
    if (edit.empty()) return false;
    llvm::SmallVector<unsigned,8> map{};
    (*editor_).finish(&map);
    (*debug_).splitRegister(reg,edit.regs(),*LIS);
    for (unsigned k=0U;k<edit.size();++k) set_stage(edit.get(k),Stage::divided);
    return true;
}

// The value loses its register. It takes another free one if there is one,
// else a value over several blocks is split once into its blocks, else it
// is spilled. taken is the register being freed, absent for the incoming
// value, which holds none.
// A block's estimated visits per entry to the function, in 1/256ths, at
// least one.
std::uint64_t Assignment::visits(const MachineBasicBlock* block) const {
    const double relative=(*frequencies_).getBlockFreqRelativeToEntryBlock(block);
    return std::max<std::uint64_t>(1U,static_cast<std::uint64_t>(relative*256.0+0.5));
}

unsigned Assignment::depth(const Register reg) const {
    const unsigned at=reg.virtRegIndex();
    return at<depths_.size()?depths_[at]:0U;
}

const llvm::MachineLoop* Assignment::home(const Register reg) const {
    const unsigned at=reg.virtRegIndex();
    return at<homes_.size()?homes_[at]:nullptr;
}

// A loop a value may be split around: one way in from a preheader where it
// is live into the header, and every exit it is live into reached only
// from the loop.
bool Assignment::fits_region(const LiveInterval& interval,const llvm::MachineLoop& loop) const {
    // Only a value with one definition: where several meet, the copies at
    // the loop's edges can be read where the value has none.
    if (interval.getNumValNums()!=1U) return false;
    // The value comes into the loop from outside only through a preheader.
    const MachineBasicBlock* preheader=loop.getLoopPreheader();
    for (const MachineBasicBlock* from : (*loop.getHeader()).predecessors()) {
        if (loop.contains(from) || !(*LIS).isLiveOutOfMBB(interval,from)) continue;
        if (from!=preheader) return false;
    }
    llvm::SmallVector<MachineBasicBlock*,8> exits{};
    loop.getExitBlocks(exits);
    for (const MachineBasicBlock* exit : exits) {
        if (!(*LIS).isLiveInToMBB(interval,exit)) continue;
        for (const MachineBasicBlock* from : (*exit).predecessors()) {
            if (!loop.contains(from) || !(*LIS).isLiveOutOfMBB(interval,from)) return false;
        }
    }
    // A value undefined on some way into a block it is live into (LLVM
    // allows that for undefined reads) is left whole: the copies at the
    // loop's edges would read it where it has no value.
    for (const MachineBasicBlock* block : loop.blocks()) {
        if (!(*LIS).isLiveInToMBB(interval,block)) continue;
        for (const MachineBasicBlock* from : (*block).predecessors()) {
            if (!(*LIS).isLiveOutOfMBB(interval,from)) return false;
        }
    }
    return true;
}

// The loop the value should keep a register in when it cannot keep one
// everywhere: of the outermost loops around its reads and writes, inside
// the loop it was split to live in if any, the one whose header runs most,
// provided the value also lives outside it.
const llvm::MachineLoop* Assignment::hot_loop(const Register reg) const {
    const LiveInterval& interval=(*LIS).getInterval(reg);
    const llvm::MachineLoop* within=home(reg);
    const llvm::MachineLoop* best=nullptr;
    std::uint64_t best_visits=0U;
    for (const llvm::MachineOperand& operand : (*MRI).reg_nodbg_operands(reg)) {
        const MachineBasicBlock* block=(*operand.getParent()).getParent();
        const llvm::MachineLoop* loop=(*loops_).getLoopFor(block);
        if (!loop) continue;
        // The outermost loop around the block, below the value's home.
        while ((*loop).getParentLoop() && (*loop).getParentLoop()!=within) loop=(*loop).getParentLoop();
        if (loop==within || (within && !(*within).contains(loop))) continue;
        const std::uint64_t runs=visits((*loop).getHeader());
        if (best && runs<=best_visits) continue;
        // It must live outside the loop too, or there is nothing to split.
        bool outside=false;
        for (const llvm::MachineOperand& other : (*MRI).reg_nodbg_operands(reg)) {
            if (!(*loop).contains((*other.getParent()).getParent())) outside=true;
        }
        if (!outside || !fits_region(interval,*loop)) continue;
        best=loop;
        best_visits=runs;
    }
    return best;
}

// The outermost loop around the point that the value is live into and
// never reads or writes inside, with a preheader and with every exit the
// value is live into reached only from the loop. Giving up its register
// there costs a save before the loop and a reload at those exits, and the
// value keeps its register everywhere else.
const llvm::MachineLoop* Assignment::quiet_loop(const Register reg,const SlotIndex point) const {
    if (!point.isValid()) return nullptr;
    const MachineBasicBlock* place=(*LIS).getMBBFromIndex(point);
    const LiveInterval& interval=(*LIS).getInterval(reg);
    const llvm::MachineLoop* loop=(*loops_).getLoopFor(place);
    const llvm::MachineLoop* best=nullptr;
    while (loop) {
        bool used=false;
        for (const llvm::MachineOperand& operand : (*MRI).reg_nodbg_operands(reg)) {
            if ((*loop).contains((*operand.getParent()).getParent())) used=true;
        }
        if (used || !(*LIS).isLiveInToMBB(interval,(*loop).getHeader())) break;
        if (fits_region(interval,*loop)) best=loop;
        loop=(*loop).getParentLoop();
    }
    return best;
}

// The value's part inside the loop becomes a value of its own, which then
// competes as any other and is spilled if it finds no register: a save at
// the end of the preheader and a reload at the top of each exit it is live
// into. The rest keeps the value's name and stage.
bool Assignment::carve(const Register reg,const llvm::MachineLoop& loop,llvm::SmallVectorImpl<Register>& made,
                       const bool inside_keeps) {
    const LiveInterval& interval=(*LIS).getInterval(reg);
    (*analysis_).analyze(&interval);
    llvm::LiveRangeEdit edit(&interval,made,*function_,*LIS,VRM,this,&DeadRemats);
    (*editor_).reset(edit,llvm::SplitEditor::SM_Speed);
    (*editor_).openIntv();
    MachineBasicBlock* preheader=loop.getLoopPreheader();
    if (preheader && (*LIS).isLiveOutOfMBB(interval,preheader)) (void)(*editor_).enterIntvAtEnd(*preheader);
    for (MachineBasicBlock* block : loop.blocks()) {
        const SlotIndex start=(*LIS).getMBBStartIdx(block);
        const SlotIndex end=(*LIS).getMBBEndIdx(block);
        if (!(*LIS).isLiveInToMBB(interval,block) && !interval.overlaps(start,end)) continue;
        (*editor_).useIntv(start,end);
    }
    llvm::SmallVector<MachineBasicBlock*,8> exits{};
    loop.getExitBlocks(exits);
    for (MachineBasicBlock* exit : exits) {
        if ((*LIS).isLiveInToMBB(interval,exit)) (void)(*editor_).leaveIntvAtTop(*exit);
    }
    llvm::SmallVector<unsigned,8> map{};
    (*editor_).finish(&map);
    (*debug_).splitRegister(reg,edit.regs(),*LIS);
    if (tracing) {
        llvm::errs()<<"  pieces of "<<llvm::printReg(reg,TRI)<<':';
        for (unsigned k=0U;k<edit.size();++k) llvm::errs()<<' '<<llvm::printReg(edit.get(k),TRI)<<'/'<<map[k];
        llvm::errs()<<'\n';
    }
    const llvm::MachineLoop* outer=home(reg);
    const unsigned next=depth(reg)+1U;
    for (unsigned k=0U;k<edit.size();++k) {
        const Register piece=edit.get(k);
        const unsigned at=piece.virtRegIndex();
        if (at>=homes_.size()) homes_.resize(at+1U,nullptr);
        if (at>=depths_.size()) depths_.resize(at+1U,0U);
        depths_[at]=static_cast<unsigned char>(next);
        if (map[k]==0U) {
            set_stage(piece,stage(reg));
            homes_[at]=outer;
        } else {
            // Inside: a value that keeps competing there, or one to spill.
            set_stage(piece,inside_keeps?Stage::fresh:Stage::divided);
            homes_[at]=&loop;
        }
    }
    return !edit.empty();
}

void Assignment::give_up(const Register reg,llvm::SmallVectorImpl<Register>& made,const MCRegister taken,const SlotIndex point) {
    if ((*VRM).hasPhys(reg)) {
        const LiveInterval& held=(*LIS).getInterval(reg);
        (*Matrix).unassign(held);
        ++totals.evicted;
        const llvm::AllocationOrder order=llvm::AllocationOrder::create(reg,*VRM,RegClassInfo,Matrix);
        for (const MCRegister physical : order) {
            if (taken && (*TRI).regsOverlap(physical,taken)) continue;
            if ((*Matrix).checkInterference(held,physical)!=LiveRegMatrix::IK_Free) continue;
            (*Matrix).assign(held,physical);
            ++totals.moved;
            if (tracing) llvm::errs()<<"  moved "<<llvm::printReg(reg,TRI)<<" to "<<llvm::printReg(physical,TRI)<<'\n';
            return;
        }
    }
    const LiveInterval& interval=(*LIS).getInterval(reg);
    if (stage(reg)==Stage::fresh && region_split() && depth(reg)<4U) {
        const llvm::MachineLoop* loop=quiet_loop(reg,point);
        if (loop && carve(reg,*loop,made,false)) {
            ++totals.carved;
            if (tracing) llvm::errs()<<"  carved "<<llvm::printReg(reg,TRI)<<" out of the loop at "<<printMBBReference(*(*loop).getHeader())<<'\n';
            (*Matrix).invalidateVirtRegs();
            return;
        }
    }
    if (stage(reg)==Stage::fresh && !(*LIS).intervalIsInOneMBB(interval)) {
        if (split(reg,made)) {
            ++totals.split;
            if (tracing) llvm::errs()<<"  split "<<llvm::printReg(reg,TRI)<<" into "<<made.size()<<" so far\n";
            (*Matrix).invalidateVirtRegs();
            return;
        }
    }
    if (!interval.isSpillable()) llvm::report_fatal_error("Priroda chose an unspillable value to give up");
    llvm::AllocationOrder order=llvm::AllocationOrder::create(reg,*VRM,RegClassInfo,Matrix);
    llvm::LiveRangeEdit edit(&interval,made,*function_,*LIS,VRM,this,&DeadRemats);
    if (tracing) llvm::errs()<<"  spill "<<llvm::printReg(reg,TRI)<<' '<<interval<<'\n';
    spiller().spill(edit,&order);
    ++totals.spilled;
    (*Matrix).invalidateVirtRegs();
}

// An unspillable value with nothing to evict: move every value in the way
// of one register to another free register, or put them all back.
MCRegister Assignment::recolor(const LiveInterval& value) {
    const llvm::AllocationOrder order=llvm::AllocationOrder::create(value.reg(),*VRM,RegClassInfo,Matrix);
    for (const MCRegister physical : order) {
        (*Matrix).invalidateVirtRegs();
        if ((*Matrix).checkInterference(value,physical)!=LiveRegMatrix::IK_VirtReg) continue;
        llvm::SmallVector<Register,8> blocking{};
        bool spillable=true;
        collect(value,physical,blocking,spillable);
        bool foreign=false;
        for (const Register reg : blocking) {
            if (by_loops() && owner_of(reg)!=current_) foreign=true;
        }
        if (foreign) continue;
        std::vector<Moved> moved{};
        for (const Register reg : blocking) {
            moved.push_back(Moved{reg,(*VRM).getPhys(reg)});
            (*Matrix).unassign((*LIS).getInterval(reg));
        }
        bool all=true;
        std::size_t placed=0U;
        for (const Register reg : blocking) {
            const LiveInterval& held=(*LIS).getInterval(reg);
            const llvm::AllocationOrder others=llvm::AllocationOrder::create(reg,*VRM,RegClassInfo,Matrix);
            bool found=false;
            for (const MCRegister other : others) {
                if ((*TRI).regsOverlap(other,physical)) continue;
                if ((*Matrix).checkInterference(held,other)!=LiveRegMatrix::IK_Free) continue;
                (*Matrix).assign(held,other);
                found=true;
                break;
            }
            if (!found) {
                all=false;
                break;
            }
            ++placed;
        }
        if (all && (*Matrix).checkInterference(value,physical)==LiveRegMatrix::IK_Free) {
            ++totals.recolored;
            return physical;
        }
        for (std::size_t k=0U;k<placed;++k) (*Matrix).unassign((*LIS).getInterval(moved[k].reg));
        for (const Moved& back : moved) (*Matrix).assign((*LIS).getInterval(back.reg),back.from);
    }
    return MCRegister();
}

// Instructions giving the value's register up would write, counted before
// anything changes: none if it can move to another free register, one
// reload or save per block it would be split into, else one per read and
// write of the value. taken is the register being freed.
std::uint64_t Assignment::cost(const Register reg,const MCRegister taken,const SlotIndex point) {
    const LiveInterval& interval=(*LIS).getInterval(reg);
    if ((*VRM).hasPhys(reg)) {
        const MCRegister current=(*VRM).getPhys(reg);
        const llvm::AllocationOrder order=llvm::AllocationOrder::create(reg,*VRM,RegClassInfo,Matrix);
        for (const MCRegister physical : order) {
            if (physical==current || (taken && (*TRI).regsOverlap(physical,taken))) continue;
            if ((*Matrix).checkInterference(interval,physical)==LiveRegMatrix::IK_Free) return 0U;
        }
    }
    if (stage(reg)==Stage::fresh && region_split() && depth(reg)<4U) {
        const llvm::MachineLoop* loop=quiet_loop(reg,point);
        if (loop) {
            std::uint64_t edges=eviction()==Evict::visits?visits((*loop).getLoopPreheader()):1U;
            llvm::SmallVector<MachineBasicBlock*,8> exits{};
            (*loop).getExitBlocks(exits);
            for (const MachineBasicBlock* exit : exits) {
                if ((*LIS).isLiveInToMBB(interval,exit)) edges=saturating_sum(edges,eviction()==Evict::visits?visits(exit):1U);
            }
            return edges;
        }
    }
    // By default each instruction counts the estimated visits of its block
    // per entry, in 1/256ths and at least one: a priority only.
    const bool weighted=eviction()==Evict::visits;
    // By loops: a value LLVM's spiller can rematerialize is never stored,
    // and each read becomes the defining instruction again, so only its
    // reads count. Through-pieces of constants are the common case.
    const bool remat=by_loops() && rematerializable(interval);
    std::uint64_t operands=0U;
    std::uint64_t pieces=0U;
    llvm::SmallVector<const MachineBasicBlock*,16> blocks{};
    for (const llvm::MachineOperand& operand : (*MRI).reg_nodbg_operands(reg)) {
        if (remat && !operand.readsReg()) continue;
        const MachineBasicBlock* block=(*operand.getParent()).getParent();
        std::uint64_t weight=1U;
        if (weighted) {
            const double relative=(*frequencies_).getBlockFreqRelativeToEntryBlock(block);
            weight=std::max<std::uint64_t>(1U,static_cast<std::uint64_t>(relative*256.0+0.5));
        }
        operands=saturating_sum(operands,weight);
        bool seen=false;
        for (const MachineBasicBlock* known : blocks) seen=seen || known==block;
        if (!seen) {
            blocks.push_back(block);
            pieces=saturating_sum(pieces,weight);
        }
    }
    if (stage(reg)==Stage::fresh && blocks.size()>1U) return pieces;
    return operands;
}

// Every value the register holds is, in its original register, defined by
// an instruction LLVM rematerializes that reads no virtual register: a
// constant. LLVM's spiller reads the original's interval for this, which
// the pieces leave intact; VirtRegAuxInfo's own test follows the copies
// between pieces instead and stops at the values they join at a header.
bool Assignment::rematerializable(const LiveInterval& value) const {
    const Register original=(*VRM).getOriginal(value.reg());
    if (!(*LIS).hasInterval(original)) return false;
    const LiveInterval& whole=(*LIS).getInterval(original);
    const llvm::TargetInstrInfo& info=*(*function_).getSubtarget().getInstrInfo();
    if (value.empty()) return false;
    for (const llvm::LiveRange::Segment& segment : value.segments) {
        const llvm::VNInfo* found=whole.getVNInfoAt(segment.start);
        if (!found || (*found).isPHIDef() || (*found).isUnused()) return false;
        const MachineInstr* definition=(*LIS).getInstructionFromIndex((*found).def);
        if (!definition || !info.isTriviallyReMaterializable(*definition)) return false;
        for (const llvm::MachineOperand& operand : (*definition).operands()) {
            if (operand.isReg() && operand.readsReg() && operand.getReg().isVirtual()) return false;
        }
    }
    return true;
}

// By loops, the parent's side of a child's decision (Callahan and Koblenz's
// memory penalty): a value whose sibling in a solved child lives in memory
// already reads or writes their shared stack slot at the child's edges. If
// those accesses weigh more than everything else the value does, keeping it
// in memory too is cheaper: the spiller deletes the accesses to its own
// slot and adds a reload or store only at the other instructions.
bool Assignment::rather_memory(const LiveInterval& value) const {
    if (!by_loops() || !value.isSpillable()) return false;
    const Register reg=value.reg();
    const int slot=(*VRM).getStackSlot((*VRM).getOriginal(reg));
    if (slot==llvm::VirtRegMap::NO_STACK_SLOT) return false;
    const llvm::TargetInstrInfo& info=*(*function_).getSubtarget().getInstrInfo();
    const bool remat=rematerializable(value);
    std::uint64_t transfers=0U;
    std::uint64_t others=0U;
    llvm::SmallVector<const MachineInstr*,16> seen{};
    for (const llvm::MachineOperand& operand : (*MRI).reg_nodbg_operands(reg)) {
        const MachineInstr& instruction=*operand.getParent();
        bool known=false;
        for (const MachineInstr* other : seen) known=known || other==&instruction;
        if (known) continue;
        seen.push_back(&instruction);
        const std::uint64_t weight=visits(instruction.getParent());
        int at=0;
        if (info.isLoadFromStackSlot(instruction,at)==reg && at==slot) {
            transfers=saturating_sum(transfers,weight);
            continue;
        }
        if (info.isStoreToStackSlot(instruction,at)==reg && at==slot) {
            transfers=saturating_sum(transfers,weight);
            continue;
        }
        if (remat && !instruction.readsRegister(reg,TRI)) continue;
        others=saturating_sum(others,weight);
    }
    return transfers>others;
}

Picked Assignment::choose(const LiveInterval& value,llvm::SmallVectorImpl<Register>& made) {
    const Register reg=value.reg();
    ++totals.taken;
    const llvm::AllocationOrder order=llvm::AllocationOrder::create(reg,*VRM,RegClassInfo,Matrix);
    if (rather_memory(value)) {
        llvm::LiveRangeEdit edit(&value,made,*function_,*LIS,VRM,this,&DeadRemats);
        if (tracing) llvm::errs()<<"  memory "<<llvm::printReg(reg,TRI)<<' '<<value<<'\n';
        llvm::AllocationOrder spill_order=llvm::AllocationOrder::create(reg,*VRM,RegClassInfo,Matrix);
        spiller().spill(edit,&spill_order);
        ++totals.memory;
        ++totals.spilled;
        (*Matrix).invalidateVirtRegs();
        return Picked{Kind::gave_up,MCRegister()};
    }
    find_partners(reg);
    MCRegister best{};
    std::uint64_t best_weight=0U;
    bool found=false;
    for (const MCRegister physical : order) {
        if ((*Matrix).checkInterference(value,physical)!=LiveRegMatrix::IK_Free) continue;
        const std::uint64_t weight=partner_weight(physical);
        if (!found || weight>best_weight) {
            best=physical;
            best_weight=weight;
            found=true;
        }
    }
    if (found) {
        if (best_weight!=0U) ++totals.preferred;
        return Picked{Kind::assign,best};
    }
    // Before anything is given up, a value that cannot have one register
    // everywhere is split around the loop it is used in most, so that it
    // competes for a register there apart from the rest of its life.
    if (stage(reg)==Stage::fresh && region_split() && depth(reg)<4U && !(*LIS).intervalIsInOneMBB(value)) {
        const llvm::MachineLoop* loop=hot_loop(reg);
        if (loop && carve(reg,*loop,made,true)) {
            ++totals.regions;
            if (tracing) llvm::errs()<<"  split "<<llvm::printReg(reg,TRI)<<" around the loop at "<<printMBBReference(*(*loop).getHeader())<<'\n';
            (*Matrix).invalidateVirtRegs();
            return Picked{Kind::gave_up,MCRegister()};
        }
    }
    const SlotIndex point=value.beginIndex();
    const Price own{cost(reg,MCRegister(),SlotIndex()),next_use(reg,point)};
    Candidate chosen{};
    bool have=false;
    for (const MCRegister physical : order) {
        if ((*Matrix).checkInterference(value,physical)!=LiveRegMatrix::IK_VirtReg) continue;
        Candidate candidate{};
        candidate.reg=physical;
        bool spillable=true;
        collect(value,physical,candidate.blocking,spillable);
        if (!spillable || candidate.blocking.empty()) {
            if (tracing && !candidate.blocking.empty()) {
                llvm::errs()<<"    held "<<llvm::printReg(physical,TRI)<<':';
                for (const Register other : candidate.blocking) {
                    const unsigned held_by=owner_of(other);
                    llvm::errs()<<' '<<llvm::printReg(other,TRI)<<"/tile "<<(held_by==unowned?-1:static_cast<int>(held_by))
                                <<((*LIS).getInterval(other).isSpillable()?"":" unspillable");
                }
                llvm::errs()<<'\n';
            }
            continue;
        }
        bool first=true;
        for (const Register other : candidate.blocking) {
            const Distance distance=next_use(other,point);
            if (first || further(candidate.price.distance,distance)) candidate.price.distance=distance;
            candidate.price.instructions=saturating_sum(candidate.price.instructions,cost(other,physical,point));
            first=false;
        }
        if (!have || sooner(candidate.price,chosen.price)) {
            chosen=candidate;
            have=true;
        }
    }
    if (tracing) {
        llvm::errs()<<"none free for "<<llvm::printReg(reg,TRI)<<':'<<(*TRI).getRegClassName((*MRI).getRegClass(reg))
                    <<" at "<<point<<" own "<<own.instructions<<' '<<own.distance.instructions<<'/'<<own.distance.visits;
        if (have) llvm::errs()<<" best "<<llvm::printReg(chosen.reg,TRI)<<' '<<chosen.price.instructions<<' '
                            <<chosen.price.distance.instructions<<'/'<<chosen.price.distance.visits<<" blocking "<<chosen.blocking.size();
        llvm::errs()<<" stage "<<static_cast<unsigned>(stage(reg))<<'\n';
    }
    if (have && (!value.isSpillable() || sooner(chosen.price,own))) {
        for (const Register other : chosen.blocking) {
            // Spilling one value in the way can erase another as its
            // snippet, or move it: only a value still holding a register
            // gives it up.
            if (!(*LIS).hasInterval(other) || (*MRI).reg_nodbg_empty(other) || !(*VRM).hasPhys(other)) continue;
            give_up(other,made,chosen.reg,point);
        }
        (*Matrix).invalidateVirtRegs();
        if ((*Matrix).checkInterference(value,chosen.reg)!=LiveRegMatrix::IK_Free)
            llvm::report_fatal_error("a register given up is still taken");
        return Picked{Kind::assign,chosen.reg};
    }
    if (!value.isSpillable()) {
        const MCRegister moved=recolor(value);
        if (moved) return Picked{Kind::assign,moved};
        return Picked{Kind::failed,MCRegister()};
    }
    give_up(reg,made,MCRegister(),SlotIndex());
    return Picked{Kind::gave_up,MCRegister()};
}

void Assignment::requeue(const llvm::SmallVectorImpl<Register>& made) {
    for (const Register reg : made) {
        // By loops what splitting and spilling make belongs to the tile
        // being allocated, except the pieces of a solved tile's shrunk
        // value, which keep its register.
        if (by_loops()) {
            if (owner_of(reg)!=unowned && owner_of(reg)!=current_) continue;
            set_owner(reg,current_);
        }
        if (!(*LIS).hasInterval(reg)) continue;
        LiveInterval& interval=(*LIS).getInterval(reg);
        if ((*MRI).reg_nodbg_empty(reg)) {
            aboutToRemoveInterval(interval);
            (*LIS).removeInterval(reg);
            continue;
        }
        enqueue(&interval);
    }
}

bool Assignment::allocate() {
    const unsigned count=(*MRI).getNumVirtRegs();
    for (unsigned k=0U;k<count;++k) {
        const Register reg=Register::index2VirtReg(k);
        if ((*MRI).reg_nodbg_empty(reg) || !(*LIS).hasInterval(reg)) continue;
        if (by_loops() && owner_of(reg)!=current_) continue;
        enqueue(&(*LIS).getInterval(reg));
    }
    std::uint64_t steps=0U;
    const std::uint64_t limit=64U*static_cast<std::uint64_t>(count)+4096U;
    for (;;) {
        const LiveInterval* next=dequeue();
        if (!next) return true;
        const LiveInterval& value=*next;
        const Register reg=value.reg();
        if ((*MRI).reg_nodbg_empty(reg)) {
            aboutToRemoveInterval(value);
            (*LIS).removeInterval(reg);
            continue;
        }
        (*Matrix).invalidateVirtRegs();
        // A bound on the walk: every value is taken a bounded number of
        // times; past this the function is abandoned to greedy.
        ++steps;
        if (steps>limit) {
            ++totals.overran;
            return false;
        }
        if (tracing) llvm::errs()<<"take "<<llvm::printReg(reg,TRI)<<' '<<value<<" stage "<<static_cast<unsigned>(stage(reg))<<'\n';
        llvm::SmallVector<Register,4> made{};
        const Picked picked=choose(value,made);
        if (picked.kind==Kind::failed) return false;
        if (picked.kind==Kind::assign) (*Matrix).assign((*LIS).getInterval(reg),picked.reg);
        requeue(made);
        restore_shrunk();
    }
}

[[nodiscard]] std::size_t instructions(const llvm::MachineFunction& function) {
    std::size_t count=0U;
    for (const MachineBasicBlock& block : function) {
        for (const MachineInstr& instruction : block) {
            if (!instruction.isDebugInstr()) ++count;
        }
    }
    return count;
}

// Every assignment is withdrawn and greedy allocates the function as it now
// stands. What Priroda changed stays, so it is counted on its own.
void Assignment::abandon(const llvm::MachineFunction& function,const std::size_t before,const std::uint64_t merged) {
    while (!queue_.empty()) queue_.pop();
    const unsigned count=(*MRI).getNumVirtRegs();
    for (unsigned k=0U;k<count;++k) {
        const Register reg=Register::index2VirtReg(k);
        if ((*VRM).hasPhys(reg)) (*Matrix).unassign((*LIS).getInterval(reg));
    }
    const std::int64_t added=static_cast<std::int64_t>(instructions(function))-static_cast<std::int64_t>(before);
    ++totals.abandoned;
    totals.abandoned_added+=added;
    totals.abandoned_merged+=merged;
    if (counting()) {
        llvm::errs()<<"STX-REGISTERS-ABANDONED "<<function.getName()<<" added "<<added<<" merged "<<merged<<'\n';
    }
}

// ---------------------------------------------------------------------------
// The second version: bottom-up by loops (docs/registers.md).

bool Assignment::is_through(const Register reg) const {
    const unsigned at=reg.virtRegIndex();
    return at<through_.size() && through_[at]!=0U;
}

unsigned Assignment::owner_of(const Register reg) const {
    const unsigned at=reg.virtRegIndex();
    return at<owners_.size()?owners_[at]:unowned;
}

void Assignment::set_owner(const Register reg,const unsigned tile) {
    const unsigned at=reg.virtRegIndex();
    if (at>=owners_.size()) owners_.resize(at+1U,unowned);
    owners_[at]=tile;
}

// outer holds inner, or is inner. The root, last, holds every tile.
bool Assignment::holds_tile(const unsigned outer,const unsigned inner) const {
    const unsigned root=static_cast<unsigned>(tiles_.size())-1U;
    if (outer==root) return true;
    if (inner==root) return false;
    const Tile& a=tiles_[outer];
    const Tile& b=tiles_[inner];
    return a.enter<=b.enter && b.enter<=a.last;
}

unsigned Assignment::tile_of(const MachineBasicBlock* block) const {
    const unsigned at=static_cast<unsigned>((*block).getNumber());
    if (at<block_tile_.size()) return block_tile_[at];
    return static_cast<unsigned>(tiles_.size())-1U;
}

bool Assignment::in_tile(const MachineBasicBlock* block,const unsigned tile) const {
    return holds_tile(tile,tile_of(block));
}

// A loop is a tile when code can be put on each of its edges: its header is
// not an EH pad, something enters it, and every exit edge into a block also
// reached from outside can be split.
bool Assignment::can_prepare(const llvm::MachineLoop& loop) const {
    const MachineBasicBlock* header=loop.getHeader();
    if ((*header).isEHPad()) return false;
    bool entered=false;
    for (const MachineBasicBlock* from : (*header).predecessors()) {
        if (!loop.contains(from)) entered=true;
    }
    if (!entered) return false;
    for (const MachineBasicBlock* block : loop.blocks()) {
        for (const MachineBasicBlock* exit : (*block).successors()) {
            if (loop.contains(exit)) continue;
            bool shared=false;
            for (const MachineBasicBlock* from : (*exit).predecessors()) {
                if (!loop.contains(from)) shared=true;
            }
            if (shared && !(*block).canSplitCriticalEdge(exit,loops_)) return false;
        }
    }
    return true;
}

// The tile tree in preorder from MachineLoopInfo's own order, kept
// innermost first (reverse preorder), with the root last. Loops that cannot
// be prepared join their parent tile. An explicit stack walks the loop
// tree, whose depth is the program's.
bool Assignment::build_tiles() {
    tiles_.clear();
    tile_by_loop_.clear();
    struct Visit {
        llvm::MachineLoop* loop{};
        unsigned parent{};
    };
    std::vector<llvm::MachineLoop*> preorder{};
    std::vector<unsigned> parents{};
    std::vector<Visit> stack{};
    std::vector<llvm::MachineLoop*> top{};
    for (llvm::MachineLoop* loop : *loops_) top.push_back(loop);
    for (std::size_t k=top.size();k>0U;--k) stack.push_back(Visit{top[k-1U],unowned});
    while (!stack.empty()) {
        const Visit visit=stack.back();
        stack.pop_back();
        unsigned below=visit.parent;
        if (can_prepare(*visit.loop)) {
            below=static_cast<unsigned>(preorder.size());
            preorder.push_back(visit.loop);
            parents.push_back(visit.parent);
        } else {
            ++local_.flattened;
        }
        const std::vector<llvm::MachineLoop*>& inner=(*visit.loop).getSubLoops();
        for (std::size_t k=inner.size();k>0U;--k) stack.push_back(Visit{inner[k-1U],below});
    }
    const unsigned count=static_cast<unsigned>(preorder.size());
    std::vector<unsigned> sizes(count,1U);
    for (unsigned k=count;k>0U;--k) {
        const unsigned at=k-1U;
        if (parents[at]!=unowned) sizes[parents[at]]+=sizes[at];
    }
    tiles_.resize(count+1U);
    for (unsigned at=0U;at<count;++at) {
        Tile& tile=tiles_[count-1U-at];
        tile.loop=preorder[at];
        tile.enter=at;
        tile.last=at+sizes[at]-1U;
        tile.parent=parents[at]==unowned?count:count-1U-parents[at];
        tile_by_loop_[preorder[at]]=count-1U-at;
    }
    tiles_[count].loop=nullptr;
    tiles_[count].parent=count;
    tiles_[count].enter=0U;
    tiles_[count].last=count;
    local_.tiles=count;
    return true;
}

// Bound on the classification work (tiles times virtual registers), and
// values with lane-tracked sub-ranges at a tile's edge, whose full copy
// would read lanes that are not live. Both decided before anything changes.
Refusal Assignment::tile_refusal() const {
    const unsigned count=(*MRI).getNumVirtRegs();
    const std::uint64_t work=static_cast<std::uint64_t>(tiles_.size())*static_cast<std::uint64_t>(count);
    if (work>(std::uint64_t{1}<<24U)) return Refusal::size;
    for (unsigned k=0U;k<count;++k) {
        const Register reg=Register::index2VirtReg(k);
        if (!(*LIS).hasInterval(reg)) continue;
        const LiveInterval& interval=(*LIS).getInterval(reg);
        if (!interval.hasSubRanges()) continue;
        for (std::size_t t=0U;t+1U<tiles_.size();++t) {
            const llvm::MachineLoop& loop=*tiles_[t].loop;
            if ((*LIS).isLiveInToMBB(interval,loop.getHeader())) return Refusal::lanes;
            llvm::SmallVector<MachineBasicBlock*,8> exits{};
            loop.getUniqueExitBlocks(exits);
            for (const MachineBasicBlock* exit : exits) {
                if ((*LIS).isLiveInToMBB(interval,exit)) return Refusal::lanes;
            }
        }
    }
    return Refusal::none;
}

struct Edge {
    MachineBasicBlock* from{};
    MachineBasicBlock* to{};
};

// Splitting an edge can rewrite the terminators of the block it leaves, and
// the new block inherits the physical live-ins of the block it reaches. LIS
// repairs virtual registers there but not the cached ranges of physical
// register units, so those units are computed again.
[[nodiscard]] std::vector<unsigned> edge_units(const llvm::TargetRegisterInfo& info,const MachineBasicBlock& from,
                                               const MachineBasicBlock& to) {
    std::vector<unsigned> units{};
    for (const MachineInstr& instruction : from.terminators()) {
        for (const llvm::MachineOperand& operand : instruction.operands()) {
            if (!operand.isReg() || !operand.getReg().isPhysical()) continue;
            for (const llvm::MCRegUnit unit : info.regunits(operand.getReg().asMCReg())) units.push_back(static_cast<unsigned>(unit));
        }
    }
    for (const MachineBasicBlock::RegisterMaskPair& live : to.liveins()) {
        for (const llvm::MCRegUnit unit : info.regunits(live.PhysReg)) units.push_back(static_cast<unsigned>(unit));
    }
    return units;
}

void recompute_units(llvm::LiveIntervals& intervals,const std::vector<unsigned>& units) {
    for (const unsigned unit : units) {
        const llvm::MCRegUnit which=static_cast<llvm::MCRegUnit>(unit);
        if (!intervals.getCachedRegUnit(which)) continue;
        intervals.removeRegUnit(which);
        (void)intervals.getRegUnit(which);
    }
}

// Every exit edge into a block also reached from outside the loop, and
// every entry edge from a block with another successor, is split, so that
// code on it runs only on that edge. The new block's estimated frequency is
// the edge's. An entry edge that cannot be split keeps its copies at the
// end of the block it leaves, which is still outside the loop.
bool Assignment::prepare_edges() {
    llvm::MachineDomTreeUpdater updater(dominators_,llvm::MachineDomTreeUpdater::UpdateStrategy::Lazy);
    for (std::size_t t=0U;t+1U<tiles_.size();++t) {
        const llvm::MachineLoop& loop=*tiles_[t].loop;
        std::vector<Edge> edges{};
        for (MachineBasicBlock* block : loop.blocks()) {
            for (MachineBasicBlock* exit : (*block).successors()) {
                if (loop.contains(exit)) continue;
                bool shared=false;
                for (const MachineBasicBlock* from : (*exit).predecessors()) {
                    if (!loop.contains(from)) shared=true;
                }
                if (shared) edges.push_back(Edge{block,exit});
            }
        }
        MachineBasicBlock* header=loop.getHeader();
        std::vector<Edge> entries{};
        for (MachineBasicBlock* from : (*header).predecessors()) {
            if (!loop.contains(from) && (*from).succ_size()>1U) entries.push_back(Edge{from,header});
        }
        for (const Edge& edge : edges) {
            const std::vector<unsigned> units=edge_units(*TRI,*edge.from,*edge.to);
            MachineBasicBlock* made=(*edge.from).SplitCriticalEdge(edge.to,*this,nullptr,&updater);
            if (!made) return false;
            recompute_units(*LIS,units);
            (*frequencies_).onEdgeSplit(*edge.from,*made,*probabilities_);
            ++local_.edges_split;
        }
        for (const Edge& edge : entries) {
            if (!(*edge.from).canSplitCriticalEdge(edge.to,loops_)) {
                ++local_.entry_unsplit;
                continue;
            }
            const std::vector<unsigned> units=edge_units(*TRI,*edge.from,*edge.to);
            MachineBasicBlock* made=(*edge.from).SplitCriticalEdge(edge.to,*this,nullptr,&updater);
            if (!made) return false;
            recompute_units(*LIS,units);
            (*frequencies_).onEdgeSplit(*edge.from,*made,*probabilities_);
            ++local_.edges_split;
        }
    }
    updater.flush();
    return true;
}

void Assignment::map_blocks() {
    const unsigned root=static_cast<unsigned>(tiles_.size())-1U;
    block_tile_.assign((*function_).getNumBlockIDs(),root);
    for (const MachineBasicBlock& block : *function_) {
        const llvm::MachineLoop* loop=(*loops_).getLoopFor(&block);
        while (loop && !tile_by_loop_.contains(loop)) loop=(*loop).getParentLoop();
        if (loop) block_tile_[static_cast<unsigned>(block.getNumber())]=tile_by_loop_.lookup(loop);
    }
}

// The register's interval is computed from its instructions. A register
// left in several pieces becomes one register per piece, each split from
// the same original, and each owned by the tile given.
void Assignment::settle(const Register reg,const unsigned tile,llvm::SmallVectorImpl<Register>& made) {
    LiveInterval& interval=(*LIS).createAndComputeVirtRegInterval(reg);
    set_owner(reg,tile);
    made.push_back(reg);
    // LIS does not report every split into components, only those its
    // dead values make; splitSeparateComponents checks connectivity itself
    // and changes nothing when there is one component.
    const Register original=(*VRM).getOriginal(reg);
    llvm::SmallVector<LiveInterval*,4> pieces{};
    (*LIS).splitSeparateComponents(interval,pieces);
    if (pieces.empty()) return;
    (*VRM).grow();
    for (const LiveInterval* piece : pieces) {
        const Register other=(*piece).reg();
        (*VRM).setIsSplitFromReg(other,original);
        set_owner(other,tile);
        made.push_back(other);
    }
}

// The register's operands inside the tile become the piece, those outside
// the rest; copies join them on the tile's edges where the register lives.
// used: it has an operand in the tile, so the piece is the tile's; else it
// is a through-piece, its parent's. The register's own interval stays only
// if it is the original, which LLVM's spiller reads for rematerialization
// at every sibling; it has no operands left and is never allocated.
void Assignment::split_value(const Register reg,const unsigned tile,const bool used,
                             const llvm::SmallVectorImpl<MachineBasicBlock*>& entering,
                             const llvm::SmallVectorImpl<MachineBasicBlock*>& exits,
                             const llvm::SmallVectorImpl<Register>& absorbed) {
    const Register original=(*VRM).getOriginal(reg);
    const LiveInterval& old=(*LIS).getInterval(reg);
    llvm::SmallVector<MachineBasicBlock*,4> into{};
    for (MachineBasicBlock* from : entering) {
        if ((*LIS).isLiveOutOfMBB(old,from)) into.push_back(from);
    }
    llvm::SmallVector<MachineBasicBlock*,8> out{};
    for (MachineBasicBlock* exit : exits) {
        if ((*LIS).isLiveInToMBB(old,exit)) out.push_back(exit);
    }
    const Register inner=(*MRI).cloneVirtualRegister(reg);
    const Register outer=(*MRI).cloneVirtualRegister(reg);
    (*VRM).grow();
    (*VRM).setIsSplitFromReg(inner,original);
    (*VRM).setIsSplitFromReg(outer,original);
    llvm::SmallVector<llvm::MachineOperand*,16> operands{};
    for (llvm::MachineOperand& operand : (*MRI).reg_operands(reg)) operands.push_back(&operand);
    for (llvm::MachineOperand* operand : operands) {
        const MachineBasicBlock* block=(*(*operand).getParent()).getParent();
        (*operand).setReg(in_tile(block,tile)?inner:outer);
    }
    const llvm::TargetInstrInfo& info=*(*function_).getSubtarget().getInstrInfo();
    // A value live through the whole tile absorbs the through-pieces its
    // children made of it: one through-piece, at the outermost loop it is
    // not used in, so nothing about it runs inside this tile.
    for (const Register child : absorbed) {
        if (!(*LIS).hasInterval(child)) continue;
        llvm::SmallVector<llvm::MachineOperand*,8> uses{};
        for (llvm::MachineOperand& operand : (*MRI).reg_operands(child)) uses.push_back(&operand);
        for (llvm::MachineOperand* operand : uses) (*operand).setReg(inner);
        (*LIS).removeInterval(child);
        set_owner(child,unowned);
        through_[child.virtRegIndex()]=0U;
        ++local_.absorbed;
    }
    if (!absorbed.empty()) {
        llvm::SmallVector<MachineInstr*,8> same{};
        for (MachineInstr& copy : (*MRI).reg_nodbg_instructions(inner)) {
            if (copy.isFullCopy() && copy.getOperand(0U).getReg()==copy.getOperand(1U).getReg()) {
                bool known=false;
                for (const MachineInstr* other : same) known=known || other==&copy;
                if (!known) same.push_back(&copy);
            }
        }
        for (MachineInstr* copy : same) {
            (*LIS).RemoveMachineInstrFromMaps(*copy);
            (*copy).eraseFromParent();
        }
    }
    for (MachineBasicBlock* from : into) {
        llvm::MachineInstrBuilder copy=llvm::BuildMI(*from,(*from).getFirstTerminator(),llvm::DebugLoc(),
                                                     info.get(llvm::TargetOpcode::COPY),inner);
        copy.addReg(outer);
        (*LIS).InsertMachineInstrInMaps(*copy.getInstr());
        ++local_.edge_copies;
    }
    for (MachineBasicBlock* exit : out) {
        const MachineBasicBlock::iterator at=(*exit).SkipPHIsAndLabels((*exit).begin());
        llvm::MachineInstrBuilder copy=llvm::BuildMI(*exit,at,llvm::DebugLoc(),info.get(llvm::TargetOpcode::COPY),outer);
        copy.addReg(inner);
        (*LIS).InsertMachineInstrInMaps(*copy.getInstr());
        ++local_.edge_copies;
    }
    (*MRI).clearKillFlags(inner);
    (*MRI).clearKillFlags(outer);
    llvm::SmallVector<Register,8> made{};
    settle(inner,used?tile:tiles_[tile].parent,made);
    if (!used) {
        through_.resize((*MRI).getNumVirtRegs(),0U);
        for (const Register piece : made) through_[piece.virtRegIndex()]=1U;
    }
    settle(outer,unowned,made);
    (*debug_).splitRegister(reg,made,*LIS);
    if (reg!=original) (*LIS).removeInterval(reg);
    if (used) ++local_.pieces;
    else ++local_.through;
    if (tracing) {
        llvm::errs()<<"  "<<(used?"piece":"through")<<' '<<llvm::printReg(reg,TRI)<<" in "
                    <<printMBBReference(*(*tiles_[tile].loop).getHeader())<<':';
        for (const Register piece : made) llvm::errs()<<' '<<llvm::printReg(piece,TRI);
        llvm::errs()<<" entry "<<into.size()<<" exit "<<out.size()<<'\n';
    }
}

// Every register no tile owns yet, against one tile, on the intervals as
// they stand: local to it, used in it and crossing its edge (a piece), or
// live through it unused (a through-piece). Registers made here are not
// classified again for this tile.
void Assignment::make_pieces(const unsigned tile) {
    const llvm::MachineLoop& loop=*tiles_[tile].loop;
    MachineBasicBlock* header=loop.getHeader();
    llvm::SmallVector<MachineBasicBlock*,4> entering{};
    for (MachineBasicBlock* from : (*header).predecessors()) {
        if (!loop.contains(from)) entering.push_back(from);
    }
    llvm::SmallVector<MachineBasicBlock*,8> exits{};
    loop.getUniqueExitBlocks(exits);
    const unsigned count=(*MRI).getNumVirtRegs();
    for (unsigned k=0U;k<count;++k) {
        const Register reg=Register::index2VirtReg(k);
        if (owner_of(reg)!=unowned) continue;
        if ((*MRI).reg_nodbg_empty(reg) || !(*LIS).hasInterval(reg)) continue;
        const LiveInterval& interval=(*LIS).getInterval(reg);
        bool crossing=(*LIS).isLiveInToMBB(interval,header);
        for (const MachineBasicBlock* exit : exits) {
            if ((*LIS).isLiveInToMBB(interval,exit)) crossing=true;
        }
        bool inside=false;
        bool outside=false;
        bool used=false;
        llvm::SmallVector<Register,4> absorbed{};
        for (const llvm::MachineOperand& operand : (*MRI).reg_nodbg_operands(reg)) {
            const MachineInstr& instruction=*operand.getParent();
            if (!in_tile(instruction.getParent(),tile)) {
                outside=true;
                continue;
            }
            inside=true;
            // A copy to or from a child's through-piece is not a use: the
            // value only passes through the child.
            if (instruction.isFullCopy()) {
                const Register a=instruction.getOperand(0U).getReg();
                const Register b=instruction.getOperand(1U).getReg();
                const Register other=a==reg?b:a;
                if (other.isVirtual() && is_through(other) && owner_of(other)==tile) {
                    bool known=false;
                    for (const Register seen : absorbed) known=known || seen==other;
                    if (!known) absorbed.push_back(other);
                    continue;
                }
            }
            used=true;
        }
        if (!crossing) {
            if (inside && !outside) set_owner(reg,tile);
            continue;
        }
        if (!used && !(*LIS).isLiveInToMBB(interval,header)) continue;
        if (used) absorbed.clear();
        split_value(reg,tile,used,entering,exits,absorbed);
    }
}

// What a solved tile passes up, for the counts and the trace: the pieces it
// needs in registers at entry and at exit, the register units its own and
// its descendants' values hold inside it, and its spill and reload
// instructions, weighted by estimated visits.
void Assignment::summarize(const unsigned tile) {
    const llvm::MachineLoop& loop=*tiles_[tile].loop;
    llvm::SmallVector<MachineBasicBlock*,8> exits{};
    loop.getUniqueExitBlocks(exits);
    std::vector<bool> units((*TRI).getNumRegUnits(),false);
    std::uint64_t entry=0U;
    std::uint64_t exit_count=0U;
    const unsigned count=(*MRI).getNumVirtRegs();
    for (unsigned k=0U;k<count;++k) {
        const Register reg=Register::index2VirtReg(k);
        const unsigned owner_tile=owner_of(reg);
        if (owner_tile==unowned || !holds_tile(tile,owner_tile)) continue;
        if (!(*LIS).hasInterval(reg) || (*MRI).reg_nodbg_empty(reg)) continue;
        const LiveInterval& interval=(*LIS).getInterval(reg);
        if (owner_tile==tile && (*LIS).isLiveInToMBB(interval,loop.getHeader())) ++entry;
        if (owner_tile==tile) {
            for (const MachineBasicBlock* exit : exits) {
                if ((*LIS).isLiveInToMBB(interval,exit)) ++exit_count;
            }
        }
        if (!(*VRM).hasPhys(reg)) continue;
        for (const llvm::MCRegUnit unit : (*TRI).regunits((*VRM).getPhys(reg))) units[static_cast<unsigned>(unit)]=true;
    }
    std::uint64_t held=0U;
    for (const bool taken : units) {
        if (taken) ++held;
    }
    const llvm::TargetInstrInfo& info=*(*function_).getSubtarget().getInstrInfo();
    const llvm::MachineFrameInfo& frame=(*function_).getFrameInfo();
    std::uint64_t spills=0U;
    std::uint64_t reloads=0U;
    for (const MachineBasicBlock* block : loop.blocks()) {
        const std::uint64_t weight=visits(block);
        for (const MachineInstr& instruction : *block) {
            int slot=0;
            if (info.isLoadFromStackSlot(instruction,slot) && frame.isSpillSlotObjectIndex(slot))
                reloads=saturating_sum(reloads,weight);
            else if (info.isStoreToStackSlot(instruction,slot) && frame.isSpillSlotObjectIndex(slot))
                spills=saturating_sum(spills,weight);
        }
    }
    local_.held+=held;
    local_.tile_spills=saturating_sum(local_.tile_spills,spills);
    local_.tile_reloads=saturating_sum(local_.tile_reloads,reloads);
    totals.entry_needs+=entry;
    totals.exit_needs+=exit_count;
    if (tracing) {
        llvm::errs()<<"STX-TILE "<<printMBBReference(*loop.getHeader())<<" depth "<<loop.getLoopDepth()<<" entry "<<entry
                    <<" exit "<<exit_count<<" held "<<held<<" spills "<<spills<<" reloads "<<reloads<<" (1/256 visits)\n";
    }
}

// A spill-slot access to a register owned by a tile outside the block's
// tile would be a parent's code inside a solved child. It must not happen.
void Assignment::check_inside() {
    const llvm::TargetInstrInfo& info=*(*function_).getSubtarget().getInstrInfo();
    const llvm::MachineFrameInfo& frame=(*function_).getFrameInfo();
    for (const MachineBasicBlock& block : *function_) {
        const unsigned here=tile_of(&block);
        for (const MachineInstr& instruction : block) {
            int slot=0;
            Register reg=info.isLoadFromStackSlot(instruction,slot);
            if (!reg || !frame.isSpillSlotObjectIndex(slot)) reg=info.isStoreToStackSlot(instruction,slot);
            if (!reg || !reg.isVirtual() || !frame.isSpillSlotObjectIndex(slot)) continue;
            const unsigned owner_tile=owner_of(reg);
            if (owner_tile==unowned || owner_tile==here || !holds_tile(owner_tile,here)) continue;
            ++local_.inside;
            if (counting()) {
                llvm::errs()<<"STX-LOOPS-INSIDE "<<(*function_).getName()<<' '<<printMBBReference(block)<<' '
                            <<llvm::printReg(reg,TRI)<<'\n';
            }
        }
    }
}

void Assignment::line_counts(const llvm::MachineFunction& function,const bool lanes) const {
    if (!counting()) return;
    const Local& l=local_;
    llvm::errs()<<"STX-LOOPS "<<function.getName()<<" tiles "<<l.tiles<<" flattened "<<l.flattened<<" edges "<<l.edges_split
                <<" entry_unsplit "<<l.entry_unsplit<<" pieces "<<l.pieces<<" through "<<l.through<<" copies "<<l.edge_copies
                <<" inside "<<l.inside<<" left_lanes "<<(lanes?1:0)<<" held "<<l.held<<" tile_spills "<<l.tile_spills
                <<" tile_reloads "<<l.tile_reloads<<'\n';
}

void add_local(const Local& l) {
    totals.tiles+=l.tiles;
    totals.flattened+=l.flattened;
    totals.edges_split+=l.edges_split;
    totals.entry_unsplit+=l.entry_unsplit;
    totals.pieces+=l.pieces;
    totals.through+=l.through;
    totals.edge_copies+=l.edge_copies;
    totals.inside+=l.inside;
    totals.held+=l.held;
    totals.tile_spills=saturating_sum(totals.tile_spills,l.tile_spills);
    totals.tile_reloads=saturating_sum(totals.tile_reloads,l.tile_reloads);
    totals.absorbed+=l.absorbed;
}

bool Assignment::allocate_tile(const unsigned tile) {
    current_=tile;
    if (tracing) {
        if (tiles_[tile].loop) llvm::errs()<<"tile "<<printMBBReference(*(*tiles_[tile].loop).getHeader())<<'\n';
        else llvm::errs()<<"tile root\n";
    }
    return allocate();
}

bool Assignment::runOnMachineFunction(llvm::MachineFunction& function) {
    function_=&function;
    owner.registers=&function.getRegInfo();
    owner.handled=false;
    owner.abandoned=false;
    owner.loops=by_loops();
    local_=Local{};
    tracing=!traced().empty() && function.getName()==llvm::StringRef(traced().data(),traced().size());
    ++totals.functions;
    llvm::VirtRegMap& map=getAnalysis<llvm::VirtRegMapWrapperLegacy>().getVRM();
    llvm::LiveIntervals& intervals=getAnalysis<llvm::LiveIntervalsWrapperPass>().getLIS();
    llvm::LiveRegMatrix& matrix=getAnalysis<llvm::LiveRegMatrixWrapperLegacy>().getLRM();
    init(map,intervals,matrix);
    const Refusal why=refusal(function);
    if (why==Refusal::assembly) ++totals.left_assembly;
    if (why==Refusal::no_class) ++totals.left_class;
    if (why==Refusal::size) ++totals.left_size;
    if (why!=Refusal::none) return false;

    llvm::SlotIndexes& indexes=getAnalysis<llvm::SlotIndexesWrapperPass>().getSI();
    loops_=&getAnalysis<llvm::MachineLoopInfoWrapperPass>().getLI();
    if (by_loops()) {
        // Tiles, and the functions they cannot take, before anything
        // changes.
        (void)build_tiles();
        const Refusal against=tile_refusal();
        if (against==Refusal::size) ++totals.left_size;
        if (against==Refusal::lanes) ++totals.left_lanes;
        if (against!=Refusal::none) {
            line_counts(function,against==Refusal::lanes);
            releaseMemory();
            return false;
        }
        probabilities_=&getAnalysis<llvm::MachineBranchProbabilityInfoWrapperPass>().getMBPI();
    }
    frequencies_=&getAnalysis<llvm::MachineBlockFrequencyInfoWrapperPass>().getMBFI();
    debug_=&getAnalysis<llvm::LiveDebugVariablesWrapperLegacy>().getLDV();
    llvm::LiveStacks& stacks=getAnalysis<llvm::LiveStacksWrapperLegacy>().getLS();
    llvm::MachineDominatorTree& dominators=getAnalysis<llvm::MachineDominatorTreeWrapperPass>().getDomTree();
    dominators_=&dominators;
    indexes.packIndexes();

    const std::uint64_t merged_before=totals.merged;
    merge_copies(function);
    const std::uint64_t merged=totals.merged-merged_before;
    if (verifying()) function.verify(LIS,&indexes,"After Priroda merged copies",&llvm::errs());
    const std::size_t before=instructions(function);

    if (by_loops()) {
        owner.handled=true;
        if (!prepare_edges()) {
            // An edge judged splittable was not: greedy allocates the
            // function as it now stands.
            ++totals.abandoned;
            owner.handled=false;
            owner.abandoned=true;
            add_local(local_);
            line_counts(function,false);
            releaseMemory();
            return true;
        }
        map_blocks();
        owners_.assign((*MRI).getNumVirtRegs(),unowned);
        for (std::size_t t=0U;t+1U<tiles_.size();++t) make_pieces(static_cast<unsigned>(t));
        const unsigned root=static_cast<unsigned>(tiles_.size())-1U;
        const unsigned count=(*MRI).getNumVirtRegs();
        for (unsigned k=0U;k<count;++k) {
            const Register reg=Register::index2VirtReg(k);
            if (owner_of(reg)==unowned && !(*MRI).reg_nodbg_empty(reg)) set_owner(reg,root);
        }
        if (verifying()) function.verify(LIS,&indexes,"After Priroda made the pieces",&llvm::errs());
        if (tracing) function.print(llvm::errs(),&indexes);
    }

    aux_=std::make_unique<llvm::VirtRegAuxInfo>(function,*LIS,*VRM,*loops_,*frequencies_);
    (*aux_).calculateSpillWeightsAndHints();
    const llvm::Spiller::RequiredAnalyses needs{*LIS,stacks,dominators,*frequencies_};
    spiller_.reset(llvm::createInlineSpiller(needs,function,*VRM,*aux_,Matrix));
    analysis_=std::make_unique<llvm::SplitAnalysis>(*VRM,*LIS,*loops_);
    editor_=std::make_unique<llvm::SplitEditor>(*analysis_,*LIS,*VRM,dominators,*frequencies_,*aux_);
    measure_loops(function);
    stages_.assign((*MRI).getNumVirtRegs(),Stage::fresh);
    homes_.assign((*MRI).getNumVirtRegs(),nullptr);
    depths_.assign((*MRI).getNumVirtRegs(),0U);

    owner.handled=true;
    bool done=true;
    if (by_loops()) {
        for (std::size_t t=0U;t<tiles_.size() && done;++t) done=allocate_tile(static_cast<unsigned>(t));
    } else {
        done=allocate();
    }
    postOptimization();
    restore_shrunk();
    if (by_loops() && done) {
        check_inside();
        for (std::size_t t=0U;t+1U<tiles_.size();++t) summarize(static_cast<unsigned>(t));
    }
    if (by_loops()) {
        add_local(local_);
        line_counts(function,false);
    }
    if (done) {
        ++totals.handled;
    } else {
        abandon(function,before,merged);
        owner.handled=false;
        owner.abandoned=true;
    }
    if (verifying()) function.verify(LIS,&indexes,"After Priroda assigned registers",&llvm::errs());
    releaseMemory();
    return true;
}

bool Assignment::doFinalization(llvm::Module&) {
    if (counting()) {
        const Totals& t=totals;
        llvm::errs()<<"STX-REGISTERS functions "<<t.functions<<" handled "<<t.handled<<" left_assembly "<<t.left_assembly
                    <<" left_class "<<t.left_class<<" left_size "<<t.left_size<<" abandoned "<<t.abandoned
                    <<" abandoned_added "<<t.abandoned_added<<" abandoned_merged "<<t.abandoned_merged<<" taken "<<t.taken
                    <<" preferred "<<t.preferred<<" merged "<<t.merged<<" refused_value "<<t.refused_value
                    <<" refused_class "<<t.refused_class<<" refused_lanes "<<t.refused_lanes<<" evicted "<<t.evicted
                    <<" moved "<<t.moved<<" split "<<t.split<<" spilled "<<t.spilled<<" recolored "<<t.recolored<<" carved "<<t.carved<<" regions "<<t.regions<<" overran "<<t.overran;
        if (by_loops()) {
            llvm::errs()<<" left_lanes "<<t.left_lanes<<" tiles "<<t.tiles<<" flattened "<<t.flattened<<" edges "<<t.edges_split
                        <<" entry_unsplit "<<t.entry_unsplit<<" pieces "<<t.pieces<<" through "<<t.through
                        <<" edge_copies "<<t.edge_copies<<" inside "<<t.inside<<" held "<<t.held<<" entry_needs "
                        <<t.entry_needs<<" exit_needs "<<t.exit_needs<<" tile_spills "<<t.tile_spills<<" tile_reloads "
                        <<t.tile_reloads<<" memory "<<t.memory<<" absorbed "<<t.absorbed;
        }
        llvm::errs()<<'\n';
    }
    totals=Totals{};
    return false;
}

// Study only, after allocation and before the rewrite, whichever allocator
// ran. Per function: who allocated it, and the copies, spills and reloads
// counted as greedy counts them for its remarks, and the callee-saved
// registers it writes, each of which costs a save and a restore.
class Report final : public llvm::MachineFunctionPass {
public:
    static char ID;
    Report();
    [[nodiscard]] llvm::StringRef getPassName() const override { return "Priroda register report"; }
    void getAnalysisUsage(llvm::AnalysisUsage& usage) const override {
        usage.addRequired<llvm::VirtRegMapWrapperLegacy>();
        usage.addRequired<llvm::LiveRegMatrixWrapperLegacy>();
        usage.addRequired<llvm::MachineBlockFrequencyInfoWrapperPass>();
        usage.setPreservesAll();
        llvm::MachineFunctionPass::getAnalysisUsage(usage);
    }
    bool runOnMachineFunction(llvm::MachineFunction& function) override;
    bool doFinalization(llvm::Module&) override {
        moves_line(llvm::errs());
        return false;
    }
};

char Report::ID=0;

void* register_report(llvm::PassRegistry& registry) {
    llvm::initializeVirtRegMapWrapperLegacyPass(registry);
    llvm::initializeLiveRegMatrixWrapperLegacyPass(registry);
    llvm::initializeMachineBlockFrequencyInfoWrapperPassPass(registry);
    llvm::PassInfo* info=new llvm::PassInfo("Priroda register report","priroda-register-report",&Report::ID,
                                            llvm::PassInfo::NormalCtor_t(llvm::callDefaultCtor<Report>),false,false);
    registry.registerPass(*info,true);
    return info;
}

void initialize_report() {
    static void* const done=register_report(*llvm::PassRegistry::getPassRegistry());
    (void)done;
}

Report::Report() : llvm::MachineFunctionPass(ID) {
    initialize_report();
}

// Static counts, and the same weighted by each block's estimated visits per
// entry to the function, in 1/256ths. The estimate is LLVM's, from branch
// weights and loop shape, not a profile.
struct Tally {
    std::uint64_t copies{};
    std::uint64_t spills{};
    std::uint64_t reloads{};
    std::uint64_t folded_spills{};
    std::uint64_t folded_reloads{};
    std::uint64_t weighted_copies{};
    std::uint64_t weighted_spills{};
    std::uint64_t weighted_reloads{};
};

[[nodiscard]] bool spill_slot(const llvm::MachineFrameInfo& frame,const llvm::MachineMemOperand* access) {
    const llvm::PseudoSourceValue* pseudo=(*access).getPseudoValue();
    if (!pseudo) return false;
    const llvm::FixedStackPseudoSourceValue* slot=llvm::dyn_cast<llvm::FixedStackPseudoSourceValue>(pseudo);
    return slot && frame.isSpillSlotObjectIndex((*slot).getFrameIndex());
}

[[nodiscard]] bool any_spill_slot(const llvm::MachineFrameInfo& frame,
                                  const llvm::SmallVectorImpl<const llvm::MachineMemOperand*>& accesses) {
    for (const llvm::MachineMemOperand* access : accesses) {
        if (spill_slot(frame,access)) return true;
    }
    return false;
}

[[nodiscard]] Register assigned(const llvm::VirtRegMap& map,const llvm::TargetRegisterInfo& info,
                                const llvm::MachineOperand& operand) {
    Register reg=operand.getReg();
    if (!reg.isVirtual()) return reg;
    reg=map.getPhys(reg);
    if (reg && operand.getSubReg()) reg=info.getSubReg(reg,operand.getSubReg());
    return reg;
}

bool Report::runOnMachineFunction(llvm::MachineFunction& function) {
    const llvm::MachineRegisterInfo& registers=function.getRegInfo();
    const llvm::TargetRegisterInfo& info=*function.getSubtarget().getRegisterInfo();
    const llvm::TargetInstrInfo& instructions=*function.getSubtarget().getInstrInfo();
    const llvm::MachineFrameInfo& frame=function.getFrameInfo();
    const llvm::VirtRegMap& map=getAnalysis<llvm::VirtRegMapWrapperLegacy>().getVRM();
    const llvm::LiveRegMatrix& matrix=getAnalysis<llvm::LiveRegMatrixWrapperLegacy>().getLRM();
    const llvm::MachineBlockFrequencyInfo& frequencies=getAnalysis<llvm::MachineBlockFrequencyInfoWrapperPass>().getMBFI();
    Tally tally{};
    for (const MachineBasicBlock& block : function) {
        const Tally before=tally;
        for (const MachineInstr& instruction : block) {
            const std::optional<llvm::DestSourcePair> copy=instructions.isCopyInstr(instruction);
            if (copy) {
                const llvm::MachineOperand& into=*(*copy).Destination;
                const llvm::MachineOperand& from=*(*copy).Source;
                if (into.getReg().isVirtual() || from.getReg().isVirtual()) {
                    if (assigned(map,info,into)!=assigned(map,info,from)) ++tally.copies;
                }
                continue;
            }
            int slot=0;
            if (instructions.isLoadFromStackSlot(instruction,slot) && frame.isSpillSlotObjectIndex(slot)) {
                ++tally.reloads;
                continue;
            }
            if (instructions.isStoreToStackSlot(instruction,slot) && frame.isSpillSlotObjectIndex(slot)) {
                ++tally.spills;
                continue;
            }
            llvm::SmallVector<const llvm::MachineMemOperand*,2> accesses{};
            if (instructions.hasLoadFromStackSlot(instruction,accesses) && any_spill_slot(frame,accesses)) {
                tally.folded_reloads+=accesses.size();
                continue;
            }
            accesses.clear();
            if (instructions.hasStoreToStackSlot(instruction,accesses) && any_spill_slot(frame,accesses))
                tally.folded_spills+=accesses.size();
        }
        const double relative=frequencies.getBlockFreqRelativeToEntryBlock(&block);
        const std::uint64_t scale=static_cast<std::uint64_t>(relative*256.0+0.5);
        tally.weighted_copies=saturating_sum(tally.weighted_copies,(tally.copies-before.copies)*scale);
        const std::uint64_t spills=tally.spills+tally.folded_spills-before.spills-before.folded_spills;
        const std::uint64_t reloads=tally.reloads+tally.folded_reloads-before.reloads-before.folded_reloads;
        tally.weighted_spills=saturating_sum(tally.weighted_spills,spills*scale);
        tally.weighted_reloads=saturating_sum(tally.weighted_reloads,reloads*scale);
    }
    const bool mine=owner.registers==&registers;
    const char* who="greedy";
    if (mine && owner.handled) who=owner.loops?"loops":"own";
    if (mine && owner.abandoned) who="abandoned";
    std::string text{};
    llvm::raw_string_ostream line(text);
    line<<"STX-ALLOC "<<who<<' '<<function.getName()<<' '<<tally.copies<<' '<<tally.spills<<' '<<tally.reloads<<' '
        <<tally.folded_spills<<' '<<tally.folded_reloads<<' '<<tally.weighted_copies<<' '<<tally.weighted_spills<<' '
        <<tally.weighted_reloads<<" csr";
    const llvm::MCPhysReg* saved=registers.getCalleeSavedRegs();
    while (saved && *saved) {
        const MCRegister reg(*saved);
        if (registers.isPhysRegModified(reg) || matrix.isPhysRegUsed(reg)) line<<' '<<info.getName(reg);
        ++saved;
    }
    line<<'\n';
    line.flush();
    llvm::errs()<<text;
    return false;
}

// Registered at start-up so that llc's -start-before and -run-pass can name
// the passes before any pipeline exists.
struct Registration {
    Registration() {
        initialize_assignment();
        initialize_report();
    }
};
const Registration registration{};
} // namespace

bool assigns_registers(const llvm::TargetMachine& machine) {
    return mode()!=Mode::off && machine.getTargetTriple().isAArch64();
}

llvm::FunctionPass* create_assignment() {
    llvm::FunctionPass* pass=new Assignment();
    return pass;
}

bool left_to_greedy(const llvm::TargetRegisterInfo&,const llvm::MachineRegisterInfo& registers,const llvm::Register) {
    const bool priroda=owner.handled && owner.registers==&registers;
    return !priroda;
}

bool reports_registers(const llvm::TargetMachine& machine) {
    return counting() && machine.getTargetTriple().isAArch64();
}

llvm::FunctionPass* create_register_report() {
    llvm::FunctionPass* pass=new Report();
    return pass;
}
} // namespace stx_llvm
