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
#include <llvm/CodeGen/MachineDominators.h>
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

[[nodiscard]] bool asked() {
    const char* raw=std::getenv("STX_REGISTERS");
    if (!raw) return false;
    const std::string_view mode(raw);
    if (mode.empty()) return false;
    if (mode=="own") return true;
    llvm::report_fatal_error("unknown STX_REGISTERS: only own is known");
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
};
thread_local Totals totals{};

// Which function greedy must leave alone. The pass runs on a function
// immediately before greedy does, so one record suffices. Only identity is
// compared; no address orders anything.
struct Owner {
    const llvm::MachineRegisterInfo* registers{};
    bool handled{};
    bool abandoned{};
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
};
struct Later {
    [[nodiscard]] bool operator()(const Waiting& a,const Waiting& b) const {
        if (a.empty!=b.empty) return b.empty;
        if (!a.empty && a.start!=b.start) return b.start<a.start;
        return a.reg>b.reg;
    }
};

enum class Stage : unsigned char { fresh, divided };
enum class Refusal { none, assembly, no_class, size };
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
    usage.setPreservesCFG();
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
    (*Matrix).unassign(interval);
    enqueue(&interval);
}

void Assignment::LRE_DidCloneVirtReg(const Register made,const Register from) {
    set_stage(made,stage(from));
    const unsigned at=made.virtRegIndex();
    if (at>=homes_.size()) homes_.resize(at+1U,nullptr);
    homes_[at]=home(from);
    if (at>=depths_.size()) depths_.resize(at+1U,0U);
    depths_[at]=static_cast<unsigned char>(depth(from));
}

void Assignment::enqueueImpl(const LiveInterval* const interval) {
    const LiveInterval& value=*interval;
    Waiting entry{};
    entry.reg=value.reg().id();
    entry.empty=value.empty();
    if (!entry.empty) entry.start=value.beginIndex();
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

void Assignment::find_partners(const Register reg) {
    partners_.clear();
    for (const MachineInstr& copy : (*MRI).reg_nodbg_instructions(reg)) {
        if (!copy.isFullCopy()) continue;
        const Register into=copy.getOperand(0U).getReg();
        const Register from=copy.getOperand(1U).getReg();
        if (into==from) continue;
        const Register other=into==reg?from:into;
        MCRegister physical{};
        if (other.isPhysical()) physical=other.asMCReg();
        else if ((*VRM).hasPhys(other)) physical=(*VRM).getPhys(other);
        else continue;
        const std::uint64_t visits=(*frequencies_).getBlockFreq(copy.getParent()).getFrequency();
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
    std::uint64_t operands=0U;
    std::uint64_t pieces=0U;
    llvm::SmallVector<const MachineBasicBlock*,16> blocks{};
    for (const llvm::MachineOperand& operand : (*MRI).reg_nodbg_operands(reg)) {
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

Picked Assignment::choose(const LiveInterval& value,llvm::SmallVectorImpl<Register>& made) {
    const Register reg=value.reg();
    ++totals.taken;
    const llvm::AllocationOrder order=llvm::AllocationOrder::create(reg,*VRM,RegClassInfo,Matrix);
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
        if (!spillable || candidate.blocking.empty()) continue;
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
        for (const Register other : chosen.blocking) give_up(other,made,chosen.reg,point);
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

bool Assignment::runOnMachineFunction(llvm::MachineFunction& function) {
    function_=&function;
    owner.registers=&function.getRegInfo();
    owner.handled=false;
    owner.abandoned=false;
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
    frequencies_=&getAnalysis<llvm::MachineBlockFrequencyInfoWrapperPass>().getMBFI();
    debug_=&getAnalysis<llvm::LiveDebugVariablesWrapperLegacy>().getLDV();
    llvm::LiveStacks& stacks=getAnalysis<llvm::LiveStacksWrapperLegacy>().getLS();
    llvm::MachineDominatorTree& dominators=getAnalysis<llvm::MachineDominatorTreeWrapperPass>().getDomTree();
    indexes.packIndexes();

    const std::uint64_t merged_before=totals.merged;
    merge_copies(function);
    const std::uint64_t merged=totals.merged-merged_before;
    if (verifying()) function.verify(LIS,&indexes,"After Priroda merged copies",&llvm::errs());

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
    const std::size_t before=instructions(function);

    owner.handled=true;
    const bool done=allocate();
    postOptimization();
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
                    <<" moved "<<t.moved<<" split "<<t.split<<" spilled "<<t.spilled<<" recolored "<<t.recolored<<" carved "<<t.carved<<" regions "<<t.regions<<" overran "<<t.overran<<'\n';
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
    if (mine && owner.handled) who="own";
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
    static const bool wanted=asked();
    return wanted && machine.getTargetTriple().isAArch64();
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
