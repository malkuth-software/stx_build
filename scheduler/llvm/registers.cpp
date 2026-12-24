#include "registers.hpp"
#include "budget.hpp"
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
#include <llvm/IR/Module.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Triple.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstring>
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
enum class Mode { off, own, loops, budget, price };
[[nodiscard]] Mode read_mode() {
    const char* raw=std::getenv("STX_REGISTERS");
    if (!raw) return Mode::off;
    const std::string_view mode(raw);
    if (mode.empty()) return Mode::off;
    if (mode=="own") return Mode::own;
    if (mode=="loops") return Mode::loops;
    if (mode=="budget") return Mode::budget;
    // Study and declared input: LLVM's greedy unchanged, its result priced.
    if (mode=="price") return Mode::price;
    llvm::report_fatal_error("unknown STX_REGISTERS: own, loops, budget or price");
}
[[nodiscard]] Mode mode() {
    static const Mode chosen=read_mode();
    return chosen;
}
[[nodiscard]] bool by_loops() {
    return mode()==Mode::loops;
}
[[nodiscard]] bool by_budget() {
    return mode()==Mode::budget;
}
// The second and third versions split edges.
[[nodiscard]] bool splits_edges() {
    return by_loops() || by_budget();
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

// Whether a function calls other than in tail position: then its prologue
// saves the return address register whichever allocator runs.
[[nodiscard]] bool calls_out(const llvm::MachineFunction& function) {
    for (const MachineBasicBlock& block : function) {
        for (const MachineInstr& instruction : block) {
            if (instruction.isCall() && !instruction.isReturn()) return true;
        }
    }
    return false;
}

// One price per kind of instruction an allocator adds, in 1/64 cycle, at the
// two ends of the Arm64 family (docs/registers.md, "Prices"): 0 the lesser
// core (Cortex-A72, its Software Optimization Guide, UAN0016A), 1 the M4
// (measured on it, bench in docs). A price is retirement, the larger of an
// issue slot and a slot of the pipe the kind needs, plus the time the
// consumer can wait: the latency less what the instructions before the use
// cover, at the core's issue width.
struct Prices {
    std::int64_t width{};
    std::int64_t store{};
    std::int64_t load{};
    std::int64_t load_wait{};
    std::int64_t op{};
    std::int64_t move_wait{};
    std::int64_t op_wait{};
    // A callee-saved register's save and restore: half a store pair and
    // half a load pair.
    std::int64_t save{};
};

constexpr unsigned ends=2U;
constexpr Prices price_of[ends]={
    Prices{3,64,64,256,32,64,64,64},
    Prices{8,32,21,192,9,58,64,26},
};

// Distances beyond this many instructions wait for nothing at either end.
constexpr std::uint32_t far_away=64U;

[[nodiscard]] std::int64_t waiting(const std::int64_t latency,const std::uint32_t distance,const std::int64_t width) {
    const std::int64_t covered=static_cast<std::int64_t>(distance)*64/width;
    return latency>covered?latency-covered:0;
}

// The cost of one added instruction of a kind in a block of the given
// weight (256 per visit), in 256ths of a cycle per entry.
enum class Added : unsigned char { store, reload, move, op, save };

[[nodiscard]] std::int64_t priced(const Added kind,const std::int64_t weight,const std::uint32_t distance,const unsigned end) {
    const Prices& at=price_of[end];
    std::int64_t each=0;
    if (kind==Added::store) each=at.store;
    if (kind==Added::reload) each=at.load+waiting(at.load_wait,distance,at.width);
    if (kind==Added::move) each=at.op+waiting(at.move_wait,distance,at.width);
    if (kind==Added::op) each=at.op+waiting(at.op_wait,distance,at.width);
    if (kind==Added::save) each=at.save;
    return (weight*each+32)/64;
}

// The end the plan is solved at: the lesser core unless STX_REGISTERS_END=m4
// (study, for the bound at the other end).
[[nodiscard]] unsigned read_end() {
    const char* raw=std::getenv("STX_REGISTERS_END");
    if (raw && std::strcmp(raw,"m4")==0) return 1U;
    return 0U;
}

[[nodiscard]] unsigned solving_end() {
    static const unsigned end=read_end();
    return end;
}

// Greedy's prices are written (STX_REGISTERS_PRICES names a directory).
[[nodiscard]] bool pricing() {
    const char* folder=std::getenv("STX_REGISTERS_PRICES");
    return folder && *folder;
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
    // The third version.
    std::uint64_t budget_plan_failed{};
    std::uint64_t budget_binding_failed{};
    std::int64_t budget_lower{};
    std::int64_t budget_plan{};
    std::uint64_t budget_greedy_cheaper{};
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
    bool budget{};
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

// The third version's records (docs/registers.md).
enum class Spot : unsigned char { entry, node, gap, exit };

// One place of a value, in its block, over the function's points.
struct Element {
    unsigned block{};
    Spot spot{Spot::node};
    MachineInstr* instr{};
    stx_budget::Place place{};
    // A definition that may be left out: what keeping it costs at each end.
    std::array<stx_budget::Cost,2> drop_at{};
};

// A change between two elements, with where its code goes, resolved before
// anything is inserted: before anchor, or at the end of block without one.
// Where a change's code goes: before an instruction that is not a
// terminator, at the top of its block, or at the end (before the
// terminators). Top and end are found only when code is inserted, after any
// edge is split, since splitting can rewrite a block's terminators.
enum class Where : unsigned char { before, top, end };

struct Anchor {
    Where where{Where::end};
    MachineInstr* instr{};
};

struct Link {
    stx_budget::Change change{};
    MachineBasicBlock* block{};
    Anchor anchor{};
    bool cross{};
    // A control-flow change placed at the top of the block it reaches.
    bool at_top{};
    // A critical edge, split only if code goes on it.
    bool split{};
    MachineBasicBlock* edge_from{};
    MachineBasicBlock* edge_to{};
    // The visits of where its code goes (256 per visit), and the
    // instructions from there to the value's next use (far_away if none in
    // that block); its raising and store priced at each end.
    stx_budget::Cost weight{};
    bool at_end{};
    std::array<stx_budget::Cost,2> raise_at{};
    std::array<stx_budget::Cost,2> store_at{};
};

// A value as the third version sees it, and its residences: final (reg,
// inv), proposed by the last solve that covered the place, and the region
// each place in a register belongs to.
struct Planned {
    bool present{};
    unsigned bank{};
    unsigned width{1U};
    bool remat{};
    bool lanes{};
    bool lowered{};
    std::vector<Element> elements{};
    std::vector<Link> links{};
    std::vector<std::uint8_t> reg{};
    std::vector<std::uint8_t> inv{};
    std::vector<std::uint8_t> decided{};
    std::vector<std::uint8_t> proposed_reg{};
    std::vector<std::uint8_t> proposed_inv{};
    std::vector<std::uint32_t> region{};
    std::vector<unsigned> tiles{};
};

struct Own {
    std::uint32_t element{};
    std::uint32_t place{};
};

struct Whole {
    unsigned tile{};
    std::uint32_t place{};
};

struct Mapped {
    unsigned reg{};
    std::vector<Own> own{};
    std::vector<Whole> whole{};
};

// One pair's map from the problem back to the function.
struct Pair {
    std::vector<std::uint32_t> local{};
    std::vector<std::uint32_t> child_first{};
    std::vector<std::uint32_t> child_end{};
    std::vector<unsigned> grand_tiles{};
    std::vector<Mapped> values{};
};

struct Curves {
    std::array<std::vector<stx_budget::Cost>,2> curve{};
    std::array<std::vector<stx_budget::Cost>,2> upper{};
};

// The places of one value in one register.
struct Region {
    unsigned value{};
    std::vector<std::uint32_t> elements{};
    unsigned depth{};
    std::uint32_t first{};
    // Across a call: only the chosen callee-saved registers will do.
    bool across{};
};

struct BudgetCounts {
    std::uint64_t tries{};
    std::uint64_t solves{};
    std::uint64_t raises{};
    std::uint64_t stores{};
    std::uint64_t remats{};
    std::uint64_t remat_weight{};
    std::uint64_t moved{};
    std::uint64_t extra{};
    std::uint64_t dead{};
    std::uint64_t forced{};
    std::uint64_t forced_weight{};
    // Moves at one place that read each other's registers in a cycle.
    std::uint64_t cycles{};
    // Study only: microseconds by phase.
    std::uint64_t us_curves{};
    std::uint64_t us_root{};
    std::uint64_t us_down{};
    std::uint64_t us_bind{};
    std::uint64_t us_realize{};
};

// Study only: microseconds since a start, for the phase times.
[[nodiscard]] std::uint64_t since(const std::chrono::steady_clock::time_point start) {
    const std::chrono::steady_clock::duration spent=std::chrono::steady_clock::now()-start;
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(spent).count());
}

// One change's code, before it is emitted: a store into the memory
// register, a move between two parts of a region, or a raising (a reload or
// a recomputation).
enum class Emitted : unsigned char { store, move, raise };

struct Emission {
    unsigned pass{};
    unsigned value{};
    std::uint32_t link{};
    Emitted kind{};
    Register memory{};
    const MachineInstr* remat_from{};
};

struct Shared {
    std::uint32_t k{};
    std::uint32_t point{};
    std::uint32_t value{};
    // The copy into the register: only the piece it reads may share it.
    const MachineInstr* copy{};
};

[[nodiscard]] bool shared_before(const Shared& a,const Shared& b) {
    if (a.k!=b.k) return a.k<b.k;
    if (a.point!=b.point) return a.point<b.point;
    return a.value<b.value;
}

// Block numbers by their place in the layout.
struct Layout {
    const std::vector<unsigned>* order{};
    [[nodiscard]] bool operator()(const unsigned a,const unsigned b) const { return (*order)[a]<(*order)[b]; }
};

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

    // The third version.
    [[nodiscard]] bool run_budget(llvm::MachineFunction& function,llvm::SlotIndexes& indexes);
    void budget_line();
    [[nodiscard]] bool budget_banks();
    void budget_fixed();
    [[nodiscard]] stx_budget::Cost budget_at(unsigned bank,unsigned m,std::uint32_t point) const;
    [[nodiscard]] bool budget_bank_of(const llvm::TargetRegisterClass* rc,unsigned& bank,unsigned& width) const;
    [[nodiscard]] std::uint32_t point_of(const MachineInstr& instruction) const;
    void budget_value(Register reg);
    void budget_price(Planned& planned) const;
    [[nodiscard]] std::uint64_t visits_of(const MachineBasicBlock* block) const;
    [[nodiscard]] unsigned tile_depth(unsigned tile) const;
    [[nodiscard]] unsigned ancestor_at(unsigned tile,unsigned depth) const;
    [[nodiscard]] bool budget_through(const Planned& planned,Register reg,unsigned tile) const;
    void budget_tree();
    void budget_lists();
    void budget_problem(unsigned tile,bool down,unsigned bank,unsigned m,stx_budget::Cost reduce,
                        stx_budget::Problem& problem,Pair& pair);
    void budget_write(const Pair& pair,const stx_budget::Plan& plan,unsigned tile,bool down);
    [[nodiscard]] stx_budget::Cost budget_kept(unsigned tile,unsigned bank) const;
    [[nodiscard]] stx_budget::Cost budget_through_units(unsigned tile,unsigned bank) const;
    [[nodiscard]] bool budget_plan(stx_budget::Cost& lower,stx_budget::Cost& upper,bool again);
    void budget_regions(std::vector<Region>& regions);
    void budget_order(Register reg,unsigned bank,llvm::SmallVectorImpl<MCRegister>& order) const;
    [[nodiscard]] bool budget_bind(std::vector<Region>& regions,std::vector<MCRegister>& chosen,unsigned& failed,bool split);
    [[nodiscard]] bool budget_free(const Planned& planned,const std::vector<std::uint32_t>& elements,MCRegister physical,
                                   const std::array<std::vector<std::vector<std::uint64_t>>,2>& occupied,
                                   std::uint32_t value) const;
    void budget_mark(const Planned& planned,const std::vector<std::uint32_t>& elements,MCRegister physical,
                     std::array<std::vector<std::vector<std::uint64_t>>,2>& occupied);
    [[nodiscard]] bool shared_with(unsigned bank,std::uint32_t k,std::uint32_t point,std::uint32_t value,
                                   const std::vector<const MachineInstr*>& copies) const;
    [[nodiscard]] bool budget_realize(const std::vector<Region>& regions,const std::vector<MCRegister>& chosen);
    [[nodiscard]] bool budget_assign(Register reg,MCRegister wanted);
    [[nodiscard]] bool budget_split_edges();
    [[nodiscard]] bool budget_emit(MachineBasicBlock& block,MachineBasicBlock::iterator where,
                                   const std::vector<std::uint32_t>& group,const std::vector<Emission>& emissions,
                                   const std::vector<Register>& piece,const std::vector<MCRegister>& chosen,
                                   std::vector<MachineInstr*>& inserted);
    [[nodiscard]] MachineBasicBlock::iterator anchor_at(MachineBasicBlock& block,const Anchor& anchor) const;
    void budget_line_counts(const llvm::MachineFunction& function,const char* status,stx_budget::Cost lower,
                            stx_budget::Cost upper) const;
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

    // The third version: the line (two points per instruction), the banks,
    // the values, the tile tree's depths, children and curves.
    std::vector<std::uint32_t> first_point_{};
    std::vector<std::uint32_t> end_point_{};
    std::vector<unsigned> layout_{};
    std::vector<std::vector<std::uint32_t>> block_calls_{};
    std::vector<SlotIndex> slots_{};
    std::vector<MachineInstr*> instrs_{};
    std::vector<std::uint8_t> calls_{};
    std::array<std::vector<MCRegister>,2> primaries_{};
    std::array<std::vector<std::uint8_t>,2> saved_{};
    std::array<std::vector<MCRegister>,2> csr_order_{};
    std::array<unsigned,2> caller_{};
    std::array<std::vector<std::vector<std::uint64_t>>,2> busy_{};
    // Points where a physical register holds a copy of a value still live:
    // that value may share it, as LLVM's interference check lets it
    // (CoalescerPair). Sorted by register, point.
    std::array<std::vector<Shared>,2> shared_{};
    // During binding: the points each register's regions cover.
    std::array<std::vector<std::vector<std::uint64_t>>,2> marked_{};
    // At a call's definition side: the caller-saved registers its mask
    // preserves (the returned this, for one) that no physical register
    // holds there.
    std::array<std::vector<std::uint8_t>,2> preserved_{};
    std::array<std::vector<std::uint16_t>,2> fixed_{};
    std::array<std::vector<std::uint16_t>,2> fixed_csr_{};
    std::array<std::vector<stx_budget::Cost>,2> penalty_{};
    std::vector<Planned> planned_{};
    std::vector<std::vector<unsigned>> values_in_{};
    std::vector<unsigned> stamp_{};
    unsigned stamp_now_{};
    std::vector<unsigned> depth_{};
    std::vector<std::vector<unsigned>> children_{};
    std::vector<Curves> curves_{};
    std::array<unsigned,2> chosen_m_{};
    BudgetCounts budget_counts_{};
    // Cuts kept between solves of one problem: the root's per bank, over
    // the callee-saved counts and the retries; each tile's down solve per
    // bank, over the retries.
    std::array<stx_budget::Warm,2> warm_root_{};
    // The last plan's cost at each end.
    std::array<stx_budget::Cost,2> upper_at_{};
    // The first try's bound for each callee-saved count, per bank.
    std::array<std::vector<stx_budget::Cost>,2> first_lower_{};
    std::vector<stx_budget::Warm> warm_down_{};
    // Where top and end anchors resolve, by block number, after the splits.
    std::vector<MachineInstr*> top_of_{};
    std::vector<MachineInstr*> end_of_{};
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
    if (splits_edges()) usage.addRequired<llvm::MachineBranchProbabilityInfoWrapperPass>();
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
    planned_.clear();
    values_in_.clear();
    curves_.clear();
    warm_root_[0].clear();
    warm_root_[1].clear();
    warm_down_.clear();
    shared_[0].clear();
    shared_[1].clear();
    slots_.clear();
    instrs_.clear();
    calls_.clear();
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
    if (by_budget() || (by_loops() && owner_of(reg)!=current_)) {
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
    if (by_budget()) {
        for (std::size_t k=0U;k<shrunk_.size();++k) {
            if (shrunk_[k].reg!=from) continue;
            const MCRegister held=shrunk_[k].from;
            shrunk_.push_back(Moved{made,held});
            break;
        }
    }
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

// ---------------------------------------------------------------------------
// The third version: one budget over two levels (docs/registers.md). The
// price solver is scheduler/llvm/budget.cpp; this is the part that knows
// LLVM: the line, the banks, each value's places, the pairs of levels, and
// turning the chosen residences into code and registers.

// Each instruction is two points: its use side (what is live as it reads)
// and its definition side (what is live as it writes).
[[nodiscard]] std::uint32_t use_side(const std::uint32_t instruction) noexcept {
    return 2U*instruction;
}

[[nodiscard]] std::uint32_t def_side(const std::uint32_t instruction) noexcept {
    return 2U*instruction+1U;
}

void Assignment::budget_line() {
    const unsigned blocks=(*function_).getNumBlockIDs();
    first_point_.assign(blocks,0U);
    end_point_.assign(blocks,0U);
    layout_.assign(blocks,0U);
    block_calls_.assign(blocks,std::vector<std::uint32_t>{});
    slots_.clear();
    instrs_.clear();
    calls_.clear();
    unsigned order=0U;
    for (MachineBasicBlock& block : *function_) {
        const unsigned number=static_cast<unsigned>(block.getNumber());
        layout_[number]=order;
        ++order;
        first_point_[number]=static_cast<std::uint32_t>(2U*instrs_.size());
        for (MachineInstr& instruction : block) {
            if (instruction.isDebugInstr()) continue;
            bool call=false;
            for (const llvm::MachineOperand& operand : instruction.operands()) {
                if (operand.isRegMask()) call=true;
            }
            const std::uint32_t at=static_cast<std::uint32_t>(instrs_.size());
            if (call) block_calls_[number].push_back(at);
            slots_.push_back((*LIS).getInstructionIndex(instruction));
            instrs_.push_back(&instruction);
            calls_.push_back(call?1U:0U);
        }
        end_point_[number]=static_cast<std::uint32_t>(2U*instrs_.size());
    }
}

// The banks: general registers by GPR64's allocation order, floating point
// by FPR128's. A primary is one register of that order; the callee-saved
// primaries are kept in allocation order, the first m of them are the ones
// a plan with m may use.
bool Assignment::budget_banks() {
    const char* names[2]={"GPR64","FPR128"};
    const llvm::MCPhysReg* saved=(*MRI).getCalleeSavedRegs();
    for (unsigned bank=0U;bank<2U;++bank) {
        primaries_[bank].clear();
        saved_[bank].clear();
        csr_order_[bank].clear();
        const llvm::TargetRegisterClass* found=nullptr;
        for (unsigned i=0U;i<(*TRI).getNumRegClasses();++i) {
            const llvm::TargetRegisterClass* rc=(*TRI).getRegClass(i);
            if (llvm::StringRef((*TRI).getRegClassName(rc))==names[bank]) found=rc;
        }
        if (!found) return false;
        // The return address register is in the callee-saved list. In a
        // function that calls (other than in tail position), every call
        // writes it and the prologue saves it anyway: it holds nothing across
        // a call and costs nothing, a caller-saved register. In a leaf it is
        // one more callee-saved register: one save, usable throughout.
        const MCRegister returns=calls_out(*function_)?(*TRI).getRARegister():MCRegister();
        for (const MCRegister physical : RegClassInfo.getOrder(found)) {
            bool callee=false;
            const llvm::MCPhysReg* walk=saved;
            while (walk && *walk) {
                if ((*TRI).regsOverlap(physical,MCRegister(*walk))) callee=true;
                ++walk;
            }
            if (returns && (*TRI).regsOverlap(physical,returns)) callee=false;
            primaries_[bank].push_back(physical);
            saved_[bank].push_back(callee?1U:0U);
            if (callee) csr_order_[bank].push_back(physical);
        }
        caller_[bank]=static_cast<unsigned>(primaries_[bank].size()-csr_order_[bank].size());
    }
    return true;
}

// Points where a physical register of the bank is live: arguments, results,
// the operands of calls. Each primary is a bit set over the points.
void Assignment::budget_fixed() {
    const std::uint32_t points=static_cast<std::uint32_t>(2U*instrs_.size());
    const std::size_t words=points/64U+1U;
    for (unsigned bank=0U;bank<2U;++bank) {
        busy_[bank].assign(primaries_[bank].size(),std::vector<std::uint64_t>(words,0U));
        shared_[bank].clear();
        fixed_[bank].assign(points,0U);
        fixed_csr_[bank].assign(points,0U);
        preserved_[bank].assign(points,0U);
        for (std::size_t k=0U;k<primaries_[bank].size();++k) {
            std::vector<std::uint64_t>& bits=busy_[bank][k];
            // Busy points a copy of a live value fills: counted for that
            // value, not for the register.
            std::vector<std::uint64_t> copied(words,0U);
            for (const llvm::MCRegUnit unit : (*TRI).regunits(primaries_[bank][k])) {
                const llvm::LiveRange& range=(*LIS).getRegUnit(unit);
                for (const llvm::LiveRange::Segment& segment : range.segments) {
                    Register source{};
                    const MachineInstr* def=(*segment.valno).isPHIDef()?nullptr:(*LIS).getInstructionFromIndex((*segment.valno).def);
                    if (def && (*def).isFullCopy() && (*def).getOperand(1U).getReg().isVirtual()) source=(*def).getOperand(1U).getReg();
                    const LiveInterval* from_interval=source && (*LIS).hasInterval(source)?&(*LIS).getInterval(source):nullptr;
                    std::vector<SlotIndex>::const_iterator from=
                        std::lower_bound(slots_.begin(),slots_.end(),segment.start.getBaseIndex());
                    for (;from!=slots_.end();++from) {
                        const SlotIndex at=*from;
                        if (!(at.getBaseIndex()<segment.end)) break;
                        const std::uint32_t i=static_cast<std::uint32_t>(from-slots_.begin());
                        const SlotIndex sides[2]={at.getBaseIndex(),at.getRegSlot()};
                        const std::uint32_t point[2]={use_side(i),def_side(i)};
                        for (unsigned s=0U;s<2U;++s) {
                            if (!range.liveAt(sides[s])) continue;
                            bits[point[s]/64U]|=std::uint64_t{1}<<(point[s]%64U);
                            if (!from_interval || !(*from_interval).liveAt(sides[s])) continue;
                            copied[point[s]/64U]|=std::uint64_t{1}<<(point[s]%64U);
                            Shared entry{};
                            entry.k=static_cast<std::uint32_t>(k);
                            entry.point=point[s];
                            entry.value=source.virtRegIndex();
                            entry.copy=def;
                            shared_[bank].push_back(entry);
                        }
                    }
                }
            }
            // Caller-saved ones are counted; callee-saved ones by their
            // place in the callee-saved order, since only the first m count
            // against a plan with m.
            // One outside that order, or past 16 places, is counted always.
            unsigned csr_index=16U;
            for (std::size_t c=0U;c<csr_order_[bank].size() && c<16U;++c) {
                if (csr_order_[bank][c]==primaries_[bank][k]) csr_index=static_cast<unsigned>(c);
            }
            for (std::uint32_t p=0U;p<points;++p) {
                if (!((bits[p/64U]>>(p%64U))&1U)) continue;
                if ((copied[p/64U]>>(p%64U))&1U) continue;
                if (saved_[bank][k] && csr_index<16U) fixed_csr_[bank][p]=static_cast<std::uint16_t>(fixed_csr_[bank][p]|(1U<<csr_index));
                else ++fixed_[bank][p];
            }
            if (saved_[bank][k]) continue;
            for (std::uint32_t i=0U;i<instrs_.size();++i) {
                if (!calls_[i]) continue;
                const std::uint32_t p=def_side(i);
                bool clobbered=false;
                for (const llvm::MachineOperand& operand : (*instrs_[i]).operands()) {
                    if (operand.isRegMask() && operand.clobbersPhysReg(primaries_[bank][k])) clobbered=true;
                }
                const bool held=((bits[p/64U]>>(p%64U))&1U) && !((copied[p/64U]>>(p%64U))&1U);
                if (!clobbered && !held) ++preserved_[bank][p];
            }
        }
        std::stable_sort(shared_[bank].begin(),shared_[bank].end(),shared_before);
    }
}

// Whether a busy point of a register is a copy of the given value made by
// one of the instructions given (sorted), the region's own.
bool Assignment::shared_with(const unsigned bank,const std::uint32_t k,const std::uint32_t point,const std::uint32_t value,
                             const std::vector<const MachineInstr*>& copies) const {
    Shared wanted{};
    wanted.k=k;
    wanted.point=point;
    wanted.value=value;
    const std::vector<Shared>& list=shared_[bank];
    const std::vector<Shared>::const_iterator found=std::lower_bound(list.begin(),list.end(),wanted,shared_before);
    if (found==list.end() || (*found).k!=k || (*found).point!=point || (*found).value!=value) return false;
    return std::binary_search(copies.begin(),copies.end(),(*found).copy);
}

// The budget at a point for a plan that may use the first m callee-saved
// primaries: across a call only those, elsewhere also every caller-saved
// one, less the primaries a physical register holds there, less the
// binding's penalty.
stx_budget::Cost Assignment::budget_at(const unsigned bank,const unsigned m,const std::uint32_t point) const {
    stx_budget::Cost base=0;
    // A physical register live here takes a unit only if the plan could
    // use it: a caller-saved one, or one of the first m callee-saved ones.
    const unsigned first_m=m>=16U?0xffffU:((1U<<m)-1U);
    const stx_budget::Cost chosen_fixed=static_cast<stx_budget::Cost>(std::popcount(static_cast<unsigned>(fixed_csr_[bank][point])&first_m));
    // Only the definition side of a call is across it: its uses read
    // before the call clobbers anything.
    if (calls_[point/2U] && (point&1U)) base=static_cast<stx_budget::Cost>(m+preserved_[bank][point])-chosen_fixed;
    else base=static_cast<stx_budget::Cost>(caller_[bank]+m)-static_cast<stx_budget::Cost>(fixed_[bank][point])-chosen_fixed;
    if (point<penalty_[bank].size()) base-=penalty_[bank][point];
    return base<0?0:base;
}

// The bank of a class and how many of its primaries one register takes.
bool Assignment::budget_bank_of(const llvm::TargetRegisterClass* rc,unsigned& bank,unsigned& width) const {
    const llvm::ArrayRef<llvm::MCPhysReg> order=RegClassInfo.getOrder(rc);
    if (order.empty()) return false;
    const MCRegister first(order[0]);
    for (unsigned b=0U;b<2U;++b) {
        unsigned count=0U;
        for (const MCRegister primary : primaries_[b]) {
            if ((*TRI).regsOverlap(primary,first)) ++count;
        }
        if (count) {
            bank=b;
            width=count;
            return true;
        }
    }
    return false;
}

std::uint32_t Assignment::point_of(const MachineInstr& instruction) const {
    const SlotIndex at=(*LIS).getInstructionIndex(instruction);
    const std::vector<SlotIndex>::const_iterator found=std::lower_bound(slots_.begin(),slots_.end(),at);
    return static_cast<std::uint32_t>(found-slots_.begin());
}

// Where code for a change goes, before anything is inserted: before an
// instruction, or at the end of the block when there is none.
[[nodiscard]] Anchor end_anchor() {
    return Anchor{Where::end,nullptr};
}

[[nodiscard]] Anchor top_anchor() {
    return Anchor{Where::top,nullptr};
}

[[nodiscard]] Anchor after_anchor(MachineInstr& instruction) {
    MachineBasicBlock& block=*instruction.getParent();
    if (instruction.isTerminator()) return end_anchor();
    MachineBasicBlock::iterator next=std::next(MachineBasicBlock::iterator(instruction));
    while (next!=block.end() && (*next).isDebugInstr()) ++next;
    if (next==block.end() || (*next).isTerminator()) return end_anchor();
    return Anchor{Where::before,&*next};
}

[[nodiscard]] Anchor before_anchor(MachineInstr& instruction) {
    if (instruction.isTerminator()) return end_anchor();
    return Anchor{Where::before,&instruction};
}

struct Visit {
    std::uint32_t point{};
    MachineInstr* instr{};
    bool use{};
    bool def{};
};

[[nodiscard]] bool earlier_visit(const Visit& a,const Visit& b) noexcept {
    return a.point<b.point;
}

// One value's places: per block where it lives, its entry, the nodes at its
// instructions and at calls it is live across, its exit, and the gaps
// between; the changes between consecutive places and across control-flow
// edges.
void Assignment::budget_value(const Register reg) {
    Planned& planned=planned_[reg.virtRegIndex()];
    planned=Planned{};
    const LiveInterval& interval=(*LIS).getInterval(reg);
    if (interval.empty()) return;
    unsigned bank=0U;
    unsigned width=1U;
    if (!budget_bank_of((*MRI).getRegClass(reg),bank,width)) return;
    planned.present=true;
    planned.bank=bank;
    planned.width=width;
    planned.lanes=interval.hasSubRanges();
    planned.remat=rematerializable(interval);
    // The blocks it lives in, in layout order.
    std::vector<unsigned> blocks{};
    for (const llvm::LiveRange::Segment& segment : interval.segments) {
        MachineBasicBlock* block=(*LIS).getMBBFromIndex(segment.start);
        llvm::MachineFunction::iterator walk(block);
        for (;walk!=(*function_).end();++walk) {
            if (!((*LIS).getMBBStartIdx(&*walk)<segment.end)) break;
            const unsigned number=static_cast<unsigned>((*walk).getNumber());
            if (stamp_[number]!=stamp_now_) {
                stamp_[number]=stamp_now_;
                blocks.push_back(number);
            }
        }
    }
    ++stamp_now_;
    std::sort(blocks.begin(),blocks.end(),Layout{&layout_});
    // Its instructions, by block.
    std::vector<Visit> visits{};
    for (llvm::MachineOperand& operand : (*MRI).reg_nodbg_operands(reg)) {
        MachineInstr& instruction=*operand.getParent();
        const std::uint32_t at=point_of(instruction);
        bool known=false;
        for (Visit& visit : visits) {
            if (visit.instr!=&instruction) continue;
            known=true;
            visit.use=visit.use || operand.readsReg();
            visit.def=visit.def || operand.isDef();
        }
        if (!known) visits.push_back(Visit{at,&instruction,operand.readsReg(),operand.isDef()});
        const unsigned tile=tile_of(instruction.getParent());
        bool seen=false;
        for (const unsigned t : planned.tiles) seen=seen || t==tile;
        if (!seen) planned.tiles.push_back(tile);
    }
    std::sort(visits.begin(),visits.end(),earlier_visit);
    std::vector<std::uint32_t> entry_of(blocks.size(),0xffffffffU);
    std::vector<std::uint32_t> exit_of(blocks.size(),0xffffffffU);
    for (std::size_t bi=0U;bi<blocks.size();++bi) {
        const unsigned number=blocks[bi];
        MachineBasicBlock* block=(*function_).getBlockNumbered(number);
        const stx_budget::Cost weight=static_cast<stx_budget::Cost>(visits_of(block));
        const bool live_in=(*LIS).isLiveInToMBB(interval,block);
        const bool live_out=(*LIS).isLiveOutOfMBB(interval,block);
        std::vector<Visit> here{};
        for (const Visit& visit : visits) {
            if ((*visit.instr).getParent()==block) here.push_back(visit);
        }
        for (const std::uint32_t call : block_calls_[number]) {
            bool operand=false;
            for (const Visit& visit : here) operand=operand || visit.point==call;
            if (operand || !interval.liveAt(slots_[call].getRegSlot()) || !interval.liveAt(slots_[call].getBaseIndex())) continue;
            here.push_back(Visit{call,instrs_[call],false,false});
        }
        std::sort(here.begin(),here.end(),earlier_visit);
        // The chain: entry, nodes, exit; a gap between two of them where the
        // value flows on and points lie between.
        const std::uint32_t none=0xffffffffU;
        std::uint32_t previous=none;
        std::uint32_t previous_end=0U;
        bool previous_flows=false;
        MachineInstr* previous_instr=nullptr;
        const std::size_t total=here.size()+(live_in?1U:0U)+(live_out?1U:0U);
        for (std::size_t k=0U;k<total;++k) {
            Element element{};
            element.block=number;
            bool flows=false;
            std::uint32_t lo=0U;
            std::uint32_t hi=0U;
            MachineInstr* instr=nullptr;
            const bool is_entry=live_in && k==0U;
            const bool is_exit=live_out && k+1U==total;
            if (is_entry) {
                element.spot=Spot::entry;
                lo=first_point_[number];
                hi=lo;
                flows=true;
            } else if (is_exit) {
                element.spot=Spot::exit;
                lo=end_point_[number];
                hi=lo;
            } else {
                const Visit& visit=here[k-(live_in?1U:0U)];
                const std::uint32_t at=visit.point;
                element.spot=Spot::node;
                element.instr=visit.instr;
                instr=visit.instr;
                element.place.use=visit.use;
                element.place.def=visit.def;
                // A recomputable value's definition may be left out (deleted,
                // the value recomputed where raised); kept, it costs its visits.
                if (planned.remat && visit.def && !visit.use)
                    element.place.drop=std::max<stx_budget::Cost>(1,static_cast<stx_budget::Cost>(visits_of((*visit.instr).getParent())));
                const bool continues=interval.liveAt(slots_[at].getDeadSlot());
                const bool reads=visit.use || !visit.def;
                lo=reads?use_side(at):def_side(at);
                hi=(continues || visit.def)?def_side(at)+1U:use_side(at)+1U;
                flows=continues;
                if (planned.lanes) element.place.fixed_register=1;
            }
            element.place.first=lo;
            element.place.count=hi-lo;
            const std::uint32_t here_index=static_cast<std::uint32_t>(planned.elements.size());
            planned.elements.push_back(element);
            if (is_entry) entry_of[bi]=here_index;
            if (is_exit) exit_of[bi]=here_index;
            if (previous!=none && previous_flows) {
                const Anchor after=previous_instr?after_anchor(*previous_instr):top_anchor();
                const Anchor before=is_exit?end_anchor():before_anchor(*instr);
                if (lo>previous_end) {
                    Element gap{};
                    gap.block=number;
                    gap.spot=Spot::gap;
                    gap.place.first=previous_end;
                    gap.place.count=lo-previous_end;
                    const std::uint32_t g=static_cast<std::uint32_t>(planned.elements.size());
                    planned.elements.push_back(gap);
                    Link into{};
                    into.change.from=previous;
                    into.change.to=g;
                    into.weight=weight;
                    into.block=block;
                    into.anchor=after;
                    planned.links.push_back(into);
                    Link out{};
                    out.change.from=g;
                    out.change.to=here_index;
                    out.weight=weight;
                    out.change.into_def=element.place.def;
                    out.block=block;
                    out.anchor=before;
                    planned.links.push_back(out);
                } else {
                    Link link{};
                    link.change.from=previous;
                    link.change.to=here_index;
                    link.weight=weight;
                    link.change.into_def=element.place.def;
                    link.block=block;
                    link.anchor=previous_instr?after:before;
                    planned.links.push_back(link);
                }
            }
            previous=here_index;
            previous_end=hi;
            previous_flows=flows;
            previous_instr=instr;
        }
    }
    // Across control-flow edges.
    for (std::size_t bi=0U;bi<blocks.size();++bi) {
        if (exit_of[bi]==0xffffffffU) continue;
        MachineBasicBlock* block=(*function_).getBlockNumbered(blocks[bi]);
        for (MachineBasicBlock* successor : (*block).successors()) {
            std::size_t si=blocks.size();
            for (std::size_t k=0U;k<blocks.size();++k) {
                if (blocks[k]==static_cast<unsigned>((*successor).getNumber())) si=k;
            }
            if (si==blocks.size() || entry_of[si]==0xffffffffU) continue;
            Link link{};
            link.change.from=exit_of[bi];
            link.change.to=entry_of[si];
            if ((*block).succ_size()==1U) {
                const stx_budget::Cost weight=static_cast<stx_budget::Cost>(visits_of(block));
                link.weight=weight;
                link.at_end=true;
                link.block=block;
                link.anchor=end_anchor();
            } else if ((*successor).pred_size()==1U) {
                const stx_budget::Cost weight=static_cast<stx_budget::Cost>(visits_of(successor));
                link.weight=weight;
                link.block=successor;
                link.anchor=top_anchor();
                link.at_top=true;
            } else if ((*block).canSplitCriticalEdge(successor,loops_)) {
                // A critical edge: code on it goes into a block split there
                // only if some change uses it, at the edge's own visits.
                const double share=(*probabilities_).getEdgeProbability(block,successor).getNumerator()/
                                   static_cast<double>(llvm::BranchProbability::getDenominator());
                const double relative=(*frequencies_).getBlockFreqRelativeToEntryBlock(block)*share;
                const stx_budget::Cost weight=std::max<stx_budget::Cost>(1,static_cast<stx_budget::Cost>(relative*256.0+0.5));
                link.weight=weight;
                link.at_end=true;
                link.block=nullptr;
                link.anchor=end_anchor();
                link.split=true;
                link.edge_from=block;
                link.edge_to=successor;
            } else {
                link.change.frozen=true;
                link.block=block;
            }
            link.cross=true;
            planned.links.push_back(link);
        }
    }
    // A value with lane-tracked sub-ranges stays in a register: a full copy
    // would read lanes that are not live.
    if (planned.lanes) {
        for (Element& element : planned.elements) element.place.fixed_register=1;
    }
    budget_price(planned);
    planned.reg.assign(planned.elements.size(),1U);
    planned.inv.assign(planned.elements.size(),1U);
    planned.decided.assign(planned.elements.size(),0U);
    planned.proposed_reg.assign(planned.elements.size(),1U);
    planned.proposed_inv.assign(planned.elements.size(),1U);
}

std::uint64_t Assignment::visits_of(const MachineBasicBlock* block) const {
    return visits(block);
}

unsigned Assignment::tile_depth(const unsigned tile) const {
    return depth_[tile];
}

// The ancestor of tile at the given depth, or tile itself.
unsigned Assignment::ancestor_at(unsigned tile,const unsigned depth) const {
    while (depth_[tile]>depth) tile=tiles_[tile].parent;
    return tile;
}

// The value lives through the tile and is used nowhere inside it.
bool Assignment::budget_through(const Planned& planned,const Register reg,const unsigned tile) const {
    if (!tiles_[tile].loop) return false;
    for (const unsigned t : planned.tiles) {
        if (holds_tile(tile,t)) return false;
    }
    return (*LIS).isLiveInToMBB((*LIS).getInterval(reg),(*tiles_[tile].loop).getHeader());
}

void Assignment::budget_tree() {
    const unsigned count=static_cast<unsigned>(tiles_.size());
    const unsigned root=count-1U;
    depth_.assign(count,0U);
    children_.assign(count,std::vector<unsigned>{});
    for (unsigned k=count;k>0U;--k) {
        const unsigned t=k-1U;
        if (t==root) continue;
        depth_[t]=depth_[tiles_[t].parent]+1U;
    }
    for (unsigned t=0U;t<root;++t) children_[tiles_[t].parent].push_back(t);
    curves_.assign(count,Curves{});
}

// The problem of one pair: the tile and its children in full (the tile's
// own blocks first, then each child's, each child's points contiguous), its
// grandchildren as curves. A value live through a child unused in it is one
// place over all the child's points; one live through a grandchild unused
// in it is one place without points. In the down pass the places at the
// tile's edges take the residence the level around chose; in the up pass
// they are free. Values through the tile itself are not in it: they are the
// units reduce, kept through by the level around.
void Assignment::budget_problem(const unsigned tile,const bool down,const unsigned bank,const unsigned m,
                                const stx_budget::Cost reduce,stx_budget::Problem& problem,Pair& pair) {
    problem=stx_budget::Problem{};
    pair=Pair{};
    const unsigned blocks=(*function_).getNumBlockIDs();
    pair.local.assign(blocks,0xffffffffU);
    std::vector<unsigned> members{};
    members.push_back(tile);
    for (const unsigned child : children_[tile]) members.push_back(child);
    std::uint32_t next=0U;
    pair.child_first.assign(members.size(),0U);
    pair.child_end.assign(members.size(),0U);
    std::vector<std::uint32_t> global{};
    for (std::size_t mi=0U;mi<members.size();++mi) {
        pair.child_first[mi]=next;
        for (const MachineBasicBlock& block : *function_) {
            const unsigned number=static_cast<unsigned>(block.getNumber());
            if (tile_of(&block)!=members[mi]) continue;
            pair.local[number]=next;
            for (std::uint32_t p=first_point_[number];p<end_point_[number];++p) global.push_back(p);
            next+=end_point_[number]-first_point_[number];
        }
        pair.child_end[mi]=next;
    }
    problem.points=next;
    problem.budget.assign(next,0);
    problem.weight.assign(next,0);
    for (std::uint32_t p=0U;p<next;++p) {
        const std::uint32_t g=global[p];
        // Negative where the units kept through cannot fit: the solver then
        // finds the pair infeasible.
        problem.budget[p]=budget_at(bank,m,g)-reduce;
        problem.weight[p]=static_cast<stx_budget::Cost>(visits_of((*instrs_[g/2U]).getParent()));
    }
    // Grandchildren, under each child.
    for (std::size_t mi=1U;mi<members.size();++mi) {
        for (const unsigned grand : children_[members[mi]]) {
            pair.grand_tiles.push_back(grand);
            stx_budget::Grandchild entry{};
            entry.curve=curves_[grand].curve[bank];
            entry.upper=curves_[grand].upper[bank];
            // Budgets depend on the callee-saved count m and the units kept
            // through only by m - h; curves are computed at the full count.
            entry.shift=static_cast<std::uint32_t>(reduce)+static_cast<std::uint32_t>(csr_order_[bank].size()-m);
            entry.weight=static_cast<stx_budget::Cost>(visits_of((*tiles_[grand].loop).getHeader()));
            problem.grandchildren.push_back(entry);
        }
    }
    for (const unsigned k : values_in_[tile]) {
        const Register reg=Register::index2VirtReg(k);
        if (!planned_[k].present || planned_[k].bank!=bank) continue;
        const Planned& planned=planned_[k];
        if (budget_through(planned,reg,tile)) continue;
        stx_budget::Value value{};
        value.width=planned.width;
        value.remat=planned.remat;
        Mapped mapped{};
        mapped.reg=k;
        const std::uint32_t none=0xffffffffU;
        std::vector<std::uint32_t> place_of(planned.elements.size(),none);
        // Places for whole children and grandchildren passed unused.
        std::vector<std::uint32_t> child_place(members.size(),none);
        for (std::size_t mi=1U;mi<members.size();++mi) {
            if (!budget_through(planned,reg,members[mi])) continue;
            stx_budget::Place place{};
            place.first=pair.child_first[mi];
            place.count=pair.child_end[mi]-pair.child_first[mi];
            place.grand_first=static_cast<std::uint32_t>(value.grand.size());
            for (std::size_t g=0U;g<pair.grand_tiles.size();++g) {
                if (tiles_[pair.grand_tiles[g]].parent==members[mi]) value.grand.push_back(static_cast<std::uint32_t>(g));
            }
            place.grand_count=static_cast<std::uint32_t>(value.grand.size())-place.grand_first;
            child_place[mi]=static_cast<std::uint32_t>(value.places.size());
            value.places.push_back(place);
            mapped.whole.push_back(Whole{members[mi],child_place[mi]});
        }
        std::vector<std::uint32_t> grand_place(pair.grand_tiles.size(),none);
        for (std::size_t g=0U;g<pair.grand_tiles.size();++g) {
            const unsigned parent=tiles_[pair.grand_tiles[g]].parent;
            bool under_whole=false;
            for (std::size_t mi=1U;mi<members.size();++mi) under_whole=under_whole || (members[mi]==parent && child_place[mi]!=none);
            if (under_whole || !budget_through(planned,reg,pair.grand_tiles[g])) continue;
            stx_budget::Place place{};
            place.grand_first=static_cast<std::uint32_t>(value.grand.size());
            value.grand.push_back(static_cast<std::uint32_t>(g));
            place.grand_count=1U;
            grand_place[g]=static_cast<std::uint32_t>(value.places.size());
            value.places.push_back(place);
        }
        for (std::size_t e=0U;e<planned.elements.size();++e) {
            const Element& element=planned.elements[e];
            const unsigned bt=tile_of((*function_).getBlockNumbered(element.block));
            if (!holds_tile(tile,bt)) continue;
            bool member=false;
            std::size_t which=0U;
            for (std::size_t mi=0U;mi<members.size();++mi) {
                if (members[mi]==bt) {
                    member=true;
                    which=mi;
                }
            }
            if (member && which>0U && child_place[which]!=none) {
                place_of[e]=child_place[which];
                continue;
            }
            if (!member) {
                // Inside a grandchild's subtree.
                const unsigned grand=ancestor_at(bt,depth_[tile]+2U);
                const unsigned parent=tiles_[grand].parent;
                for (std::size_t mi=1U;mi<members.size();++mi) {
                    if (members[mi]==parent && child_place[mi]!=none) place_of[e]=child_place[mi];
                }
                if (place_of[e]!=none) continue;
                for (std::size_t g=0U;g<pair.grand_tiles.size();++g) {
                    if (pair.grand_tiles[g]==grand && grand_place[g]!=none) place_of[e]=grand_place[g];
                }
                continue;
            }
            stx_budget::Place place=element.place;
            place.first=pair.local[element.block]+(element.place.first-first_point_[element.block]);
            if (element.spot==Spot::exit) place.first=pair.local[element.block]+(end_point_[element.block]-first_point_[element.block]);
            place.grand_first=0U;
            place.grand_count=0U;
            place_of[e]=static_cast<std::uint32_t>(value.places.size());
            mapped.own.push_back(Own{static_cast<std::uint32_t>(e),place_of[e]});
            value.places.push_back(place);
        }
        if (value.places.empty()) continue;
        for (const Link& link : planned.links) {
            const std::uint32_t a=place_of[link.change.from];
            const std::uint32_t b=place_of[link.change.to];
            if (a!=none && b!=none) {
                if (a==b) continue;
                stx_budget::Change change=link.change;
                change.from=a;
                change.to=b;
                value.changes.push_back(change);
                continue;
            }
            if (!down) continue;
            // An edge to the level around: the place on this side keeps the
            // residence the level around chose.
            const std::uint32_t inside=a!=none?a:b;
            const std::uint32_t element=a!=none?link.change.from:link.change.to;
            const std::uint32_t outside_element=a!=none?link.change.to:link.change.from;
            if (inside==none) continue;
            const unsigned ot=tile_of((*function_).getBlockNumbered(planned.elements[outside_element].block));
            if (holds_tile(tile,ot)) continue;
            stx_budget::Place& place=value.places[inside];
            place.fixed_register=static_cast<std::int8_t>(planned.proposed_reg[element]);
            // Entering, memory is as the level around left it. Leaving,
            // memory must be valid where the level around relies on it; where
            // it does not, valid memory does no harm.
            const bool entering=b!=none;
            if (entering || !planned.proposed_inv[element])
                place.fixed_invalid=static_cast<std::int8_t>(planned.proposed_inv[element]);
        }
        pair.values.push_back(mapped);
        problem.values.push_back(value);
    }
}

// The labels of a solved pair: proposals for its places; in the down pass,
// final for the tile's own blocks and, for values passing a child unused,
// for every element in that child's subtree.
void Assignment::budget_write(const Pair& pair,const stx_budget::Plan& plan,const unsigned tile,const bool down) {
    for (std::size_t v=0U;v<pair.values.size();++v) {
        const Mapped& mapped=pair.values[v];
        Planned& planned=planned_[mapped.reg];
        for (const Own& own : mapped.own) {
            planned.proposed_reg[own.element]=plan.in_register[v][own.place];
            planned.proposed_inv[own.element]=plan.invalid[v][own.place];
            if (!down) continue;
            if (tile_of((*function_).getBlockNumbered(planned.elements[own.element].block))!=tile) continue;
            planned.reg[own.element]=plan.in_register[v][own.place];
            planned.inv[own.element]=plan.invalid[v][own.place];
            planned.decided[own.element]=1U;
        }
        if (!down) continue;
        for (const Whole& whole : mapped.whole) {
            for (std::size_t e=0U;e<planned.elements.size();++e) {
                const unsigned bt=tile_of((*function_).getBlockNumbered(planned.elements[e].block));
                if (!holds_tile(whole.tile,bt)) continue;
                planned.reg[e]=plan.in_register[v][whole.place];
                planned.inv[e]=plan.invalid[v][whole.place];
                planned.proposed_reg[e]=planned.reg[e];
                planned.proposed_inv[e]=planned.inv[e];
                planned.decided[e]=1U;
            }
        }
    }
}

// Units of the bank kept through the tile by the level around, from the
// residences already final at its header.
stx_budget::Cost Assignment::budget_kept(const unsigned tile,const unsigned bank) const {
    stx_budget::Cost units=0;
    const MachineBasicBlock* header=(*tiles_[tile].loop).getHeader();
    for (const unsigned k : values_in_[tile]) {
        const Planned& planned=planned_[k];
        if (!planned.present || planned.bank!=bank) continue;
        if (!budget_through(planned,Register::index2VirtReg(k),tile)) continue;
        for (std::size_t e=0U;e<planned.elements.size();++e) {
            const Element& element=planned.elements[e];
            if (element.spot!=Spot::entry || element.block!=static_cast<unsigned>((*header).getNumber())) continue;
            if (planned.reg[e]) units+=planned.width;
        }
    }
    return units;
}

stx_budget::Cost Assignment::budget_through_units(const unsigned tile,const unsigned bank) const {
    stx_budget::Cost units=0;
    for (const unsigned k : values_in_[tile]) {
        const Planned& planned=planned_[k];
        if (!planned.present || planned.bank!=bank) continue;
        if (budget_through(planned,Register::index2VirtReg(k),tile)) units+=planned.width;
    }
    return units;
}

// Greedy's prices, the declared input STX_REGISTERS_GREEDY_PRICES: lines of
// source, function and its price at each end, sorted once and searched by
// name.
struct Priced {
    std::string key{};
    std::array<stx_budget::Cost,2> price{};
};

[[nodiscard]] bool key_before(const Priced& a,const Priced& b) {
    return a.key<b.key;
}

[[nodiscard]] std::vector<Priced> read_prices() {
    std::vector<Priced> table{};
    const char* path=std::getenv("STX_REGISTERS_GREEDY_PRICES");
    if (!path || !*path) return table;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> file=llvm::MemoryBuffer::getFile(path,false,false);
    if (!file) llvm::report_fatal_error("cannot read STX_REGISTERS_GREEDY_PRICES");
    llvm::StringRef rest=(*(*file)).getBuffer();
    while (!rest.empty()) {
        const std::pair<llvm::StringRef,llvm::StringRef> line=rest.split('\n');
        rest=line.second;
        const size_t second=line.first.rfind('\t');
        if (second==llvm::StringRef::npos || second==0U) continue;
        const size_t first=line.first.rfind('\t',second-1U);
        if (first==llvm::StringRef::npos) continue;
        Priced entry{};
        entry.key=line.first.substr(0,first).str();
        long long lesser=0;
        long long m4=0;
        if (line.first.substr(first+1,second-first-1).getAsInteger(10,lesser)) continue;
        if (line.first.substr(second+1).getAsInteger(10,m4)) continue;
        entry.price[0]=static_cast<stx_budget::Cost>(lesser);
        entry.price[1]=static_cast<stx_budget::Cost>(m4);
        table.push_back(entry);
    }
    std::stable_sort(table.begin(),table.end(),key_before);
    return table;
}

// Greedy's price for the function, if the table has it.
[[nodiscard]] bool greedy_price(const llvm::MachineFunction& function,std::array<stx_budget::Cost,2>& price) {
    static const std::vector<Priced> table=read_prices();
    if (table.empty()) return false;
    Priced wanted{};
    wanted.key=(*function.getFunction().getParent()).getSourceFileName()+"\t"+function.getName().str();
    const std::vector<Priced>::const_iterator found=std::lower_bound(table.begin(),table.end(),wanted,key_before);
    if (found==table.end() || (*found).key!=wanted.key) return false;
    price=(*found).price;
    return true;
}

// m callee-saved registers saved and restored once per entry (256).
[[nodiscard]] stx_budget::Cost saved_cost_at(const unsigned m,const unsigned end) noexcept {
    return static_cast<stx_budget::Cost>(m)*priced(Added::save,256,0U,end);
}

[[nodiscard]] stx_budget::Cost saved_cost(const unsigned m) noexcept {
    return saved_cost_at(m,solving_end());
}

// Up, the callee-saved choice at the root, down. False when no feasible
// plan was found; lower and upper are the function's bounds.
// again: a retry after a binding failure. It only lowered budgets, so the
// curves of the first try are still lower bounds and are kept; the root,
// over every callee-saved count, and the down pass are solved again.
bool Assignment::budget_plan(stx_budget::Cost& lower,stx_budget::Cost& upper,const bool again) {
    const unsigned root=static_cast<unsigned>(tiles_.size())-1U;
    stx_budget::Settings curve_settings{};
    curve_settings.steps=8U;
    curve_settings.repair_every=4U;
    stx_budget::Settings settings{};
    std::chrono::steady_clock::time_point phase=std::chrono::steady_clock::now();
    for (unsigned t=0U;t<root && !again;++t) {
        if (depth_[t]<2U) continue;
        for (unsigned bank=0U;bank<2U;++bank) {
            // h runs over the units kept through it and every callee-saved
            // register a smaller m leaves out.
            const stx_budget::Cost most=static_cast<stx_budget::Cost>(primaries_[bank].size());
            stx_budget::Cost through=budget_through_units(t,bank)+static_cast<stx_budget::Cost>(csr_order_[bank].size());
            if (through>most) through=most;
            std::vector<stx_budget::Cost>& curve=curves_[t].curve[bank];
            curve.assign(static_cast<std::size_t>(through)+1U,stx_budget::infinite);
            std::vector<stx_budget::Cost>& upper_curve=curves_[t].upper[bank];
            upper_curve.assign(static_cast<std::size_t>(through)+1U,stx_budget::infinite);
            std::vector<stx_budget::Cost> lambda{};
            std::vector<stx_budget::Cost> mu{};
            stx_budget::Warm warm{};
            stx_budget::Cost previous=-stx_budget::infinite;
            // Solved at h = 0..4, then at doubling steps; between two solved
            // points the curve keeps the lower one's bound, still a lower
            // bound since the least cost never falls as h grows.
            stx_budget::Cost h=0;
            bool open=true;
            while (open && h<=through) {
                stx_budget::Problem problem{};
                Pair pair{};
                budget_problem(t,false,bank,static_cast<unsigned>(csr_order_[bank].size()),h,problem,pair);
                const stx_budget::Plan plan=stx_budget::solve(problem,curve_settings,lambda,mu,warm);
                ++budget_counts_.solves;
                if (plan.lower>=stx_budget::infinite) break;
                previous=std::max(previous,plan.lower);
                const stx_budget::Cost repaired=plan.feasible?std::max(plan.upper,previous):stx_budget::infinite;
                const stx_budget::Cost next=h<4?h+1:h+h/2;
                for (stx_budget::Cost k=h;k<next && k<=through;++k) {
                    curve[static_cast<std::size_t>(k)]=previous;
                    upper_curve[static_cast<std::size_t>(k)]=repaired;
                }
                if (problem.values.empty() && problem.grandchildren.empty()) {
                    for (stx_budget::Cost k=next;k<=through;++k) {
                        curve[static_cast<std::size_t>(k)]=previous;
                        upper_curve[static_cast<std::size_t>(k)]=repaired;
                    }
                    open=false;
                }
                h=next;
            }
        }
    }
    budget_counts_.us_curves+=since(phase);
    phase=std::chrono::steady_clock::now();
    lower=0;
    upper=0;
    for (unsigned bank=0U;bank<2U;++bank) {
        bool found=false;
        stx_budget::Cost best_lower=stx_budget::infinite;
        stx_budget::Cost best_upper=stx_budget::infinite;
        stx_budget::Plan best{};
        Pair best_pair{};
        std::vector<stx_budget::Cost> lambda{};
        std::vector<stx_budget::Cost> mu{};
        const unsigned most=static_cast<unsigned>(csr_order_[bank].size());
        // A retry only lowers budgets, so each count's bound from the first
        // try still holds: counts are taken in the order of those bounds,
        // and one whose bound with its saves reaches the best plan so far
        // is not solved again (it cannot win).
        // A count the first sweep did not solve has bound zero: its saves
        // alone then decide.
        if (!again) first_lower_[bank].assign(most+1U,0);
        std::vector<unsigned> counts{};
        for (unsigned m=0U;m<=most;++m) counts.push_back(m);
        if (again) {
            const std::vector<stx_budget::Cost>& known=first_lower_[bank];
            for (std::size_t a=1U;a<counts.size();++a) {
                const unsigned moving=counts[a];
                std::size_t b=a;
                while (b>0U && known[counts[b-1U]]+saved_cost(counts[b-1U])>known[moving]+saved_cost(moving)) {
                    counts[b]=counts[b-1U];
                    --b;
                }
                counts[b]=moving;
            }
        }
        for (const unsigned m : counts) {
            if (again && found && first_lower_[bank][m]+saved_cost(m)>=best_upper) continue;
            stx_budget::Problem problem{};
            Pair pair{};
            budget_problem(root,true,bank,m,0,problem,pair);
            const stx_budget::Plan plan=stx_budget::solve(problem,settings,lambda,mu,warm_root_[bank]);
            ++budget_counts_.solves;
            if (tracing) llvm::errs()<<"  root bank "<<bank<<" m "<<m<<" lower "<<plan.lower<<" feasible "<<plan.feasible
                                    <<" upper "<<plan.upper<<" saves "<<saved_cost(m)<<'\n';
            if (plan.lower<stx_budget::infinite) best_lower=std::min(best_lower,plan.lower+saved_cost(m));
            if (!again) first_lower_[bank][m]=plan.lower<stx_budget::infinite?plan.lower:stx_budget::infinite;
            if (!plan.feasible) continue;
            const stx_budget::Cost total=plan.upper+saved_cost(m);
            if (!found || total<best_upper) {
                found=true;
                best_upper=total;
                best=plan;
                best_pair=pair;
                chosen_m_[bank]=m;
            }
            if (problem.values.empty()) break;
            // The saves of one more register alone cost more than the best.
            if (!again && found && saved_cost(m+1U)>=best_upper) break;
        }
        if (!found) return false;
        // The counts the sweep left out cost at least their saves, above the
        // best plan: the bound is the lesser of the two.
        lower+=std::min(best_lower,best_upper);
        budget_write(best_pair,best,root,true);
    }
    budget_counts_.us_root+=since(phase);
    phase=std::chrono::steady_clock::now();
    // Down: each tile in preorder, with the level around fixed at its edges.
    for (unsigned k=root;k>0U;--k) {
        const unsigned t=k-1U;
        for (unsigned bank=0U;bank<2U;++bank) {
            const stx_budget::Cost kept=budget_kept(t,bank);
            stx_budget::Problem problem{};
            Pair pair{};
            budget_problem(t,true,bank,chosen_m_[bank],kept,problem,pair);
            if (problem.values.empty()) continue;
            std::vector<stx_budget::Cost> lambda{};
            std::vector<stx_budget::Cost> mu{};
            const stx_budget::Plan plan=stx_budget::solve(problem,settings,lambda,mu,warm_down_[2U*t+bank]);
            ++budget_counts_.solves;
            if (!plan.feasible) {
                if (tracing) llvm::errs()<<"  down solve infeasible: tile "<<printMBBReference(*(*tiles_[t].loop).getHeader())
                                        <<" bank "<<bank<<" kept "<<kept<<" lower "<<plan.lower<<'\n';
                return false;
            }
            budget_write(pair,plan,t,true);
        }
    }
    budget_counts_.us_down+=since(phase);
    // The plan's cost over every value, with every change, and the saves.
    const unsigned count=(*MRI).getNumVirtRegs();
    for (unsigned k=0U;k<count && k<planned_.size();++k) {
        const Planned& planned=planned_[k];
        if (!planned.present) continue;
        for (std::size_t e=0U;e<planned.decided.size();++e) {
            if (planned.decided[e]) continue;
            if (tracing) llvm::errs()<<"  undecided: "<<llvm::printReg(Register::index2VirtReg(k),TRI)<<" element "<<e
                                    <<" in "<<printMBBReference(*(*function_).getBlockNumbered(planned.elements[e].block))<<'\n';
            return false;
        }
        stx_budget::Value value{};
        for (const Element& element : planned.elements) value.places.push_back(element.place);
        for (const Link& link : planned.links) value.changes.push_back(link.change);
        upper=stx_budget::Cost(upper+stx_budget::real_cost(value,planned.reg,planned.inv));
    }
    upper+=saved_cost(chosen_m_[0])+saved_cost(chosen_m_[1]);
    // The same plan priced at both ends.
    for (unsigned end=0U;end<ends;++end) {
        stx_budget::Cost total=saved_cost_at(chosen_m_[0],end)+saved_cost_at(chosen_m_[1],end);
        for (unsigned k=0U;k<count && k<planned_.size();++k) {
            const Planned& planned=planned_[k];
            if (!planned.present) continue;
            for (const Link& link : planned.links) {
                const std::uint32_t a=link.change.from;
                const std::uint32_t b=link.change.to;
                if (link.change.frozen) continue;
                if (!planned.reg[a] && planned.reg[b]) total+=link.raise_at[end];
                if (planned.inv[a] && !planned.inv[b]) total+=link.store_at[end];
            }
            for (std::size_t e=0U;e<planned.elements.size();++e) {
                const Element& element=planned.elements[e];
                if (element.place.drop>0 && planned.remat && element.place.def && !element.place.use &&
                    element.place.fixed_register!=1 && !planned.reg[e])
                    total-=element.drop_at[end];
            }
        }
        upper_at_[end]=total;
    }
    return true;
}

// Every value is listed in each tile its places lie in and in every tile
// around those.
void Assignment::budget_lists() {
    values_in_.assign(tiles_.size(),std::vector<unsigned>{});
    std::vector<unsigned> seen(tiles_.size(),0xffffffffU);
    for (unsigned k=0U;k<planned_.size();++k) {
        const Planned& planned=planned_[k];
        if (!planned.present) continue;
        for (const Element& element : planned.elements) {
            unsigned t=tile_of((*function_).getBlockNumbered(element.block));
            for (;;) {
                if (seen[t]!=k) {
                    seen[t]=k;
                    values_in_[t].push_back(k);
                }
                if (tiles_[t].parent==t) break;
                t=tiles_[t].parent;
            }
        }
    }
    for (std::vector<unsigned>& list : values_in_) std::sort(list.begin(),list.end());
}

// Regions across a call first, since only callee-saved registers suit
// them; then top-down by level, then along the line.
[[nodiscard]] bool earlier_region(const Region& a,const Region& b) noexcept {
    if (a.across!=b.across) return a.across;
    if (a.depth!=b.depth) return a.depth<b.depth;
    if (a.first!=b.first) return a.first<b.first;
    if (a.value!=b.value) return a.value<b.value;
    return a.elements[0]<b.elements[0];
}

[[nodiscard]] std::uint32_t find_root(std::vector<std::uint32_t>& parent,std::uint32_t x) {
    while (parent[x]!=x) {
        parent[x]=parent[parent[x]];
        x=parent[x];
    }
    return x;
}

// The places a value holds a register in, joined where a change keeps it
// there: each such region becomes one register. A value never lowered is
// one region, its own register.
void Assignment::budget_regions(std::vector<Region>& regions) {
    regions.clear();
    for (unsigned k=0U;k<planned_.size();++k) {
        Planned& planned=planned_[k];
        if (!planned.present) continue;
        const std::uint32_t count=static_cast<std::uint32_t>(planned.elements.size());
        planned.region.assign(count,0xffffffffU);
        bool lowered=false;
        for (const std::uint8_t r : planned.reg) lowered=lowered || !r;
        planned.lowered=lowered;
        std::vector<std::uint32_t> parent(count,0U);
        for (std::uint32_t e=0U;e<count;++e) parent[e]=e;
        for (const Link& link : planned.links) {
            if (!planned.reg[link.change.from] || !planned.reg[link.change.to]) continue;
            const std::uint32_t a=find_root(parent,link.change.from);
            const std::uint32_t b=find_root(parent,link.change.to);
            if (a!=b) parent[std::max(a,b)]=std::min(a,b);
        }
        std::vector<std::uint32_t> index(count,0xffffffffU);
        for (std::uint32_t e=0U;e<count;++e) {
            if (!planned.reg[e]) continue;
            const std::uint32_t root=lowered?find_root(parent,e):0U;
            if (index[root]==0xffffffffU) {
                index[root]=static_cast<std::uint32_t>(regions.size());
                Region region{};
                region.value=k;
                region.depth=0xffffffffU;
                region.first=0xffffffffU;
                regions.push_back(region);
            }
            Region& region=regions[index[root]];
            region.elements.push_back(e);
            const Element& element=planned.elements[e];
            region.depth=std::min(region.depth,depth_[tile_of((*function_).getBlockNumbered(element.block))]);
            region.first=std::min(region.first,element.place.first);
            for (std::uint32_t p=element.place.first;p<element.place.first+element.place.count;++p) {
                if (calls_[p/2U] && (p&1U)) region.across=true;
            }
        }
    }
    std::sort(regions.begin(),regions.end(),earlier_region);
    for (std::uint32_t r=0U;r<regions.size();++r) {
        Planned& planned=planned_[regions[r].value];
        for (const std::uint32_t e : regions[r].elements) planned.region[e]=r;
    }
}

// The physical registers a value of this class may take under the plan's
// callee-saved choice, in LLVM's allocation order.
void Assignment::budget_order(const Register reg,const unsigned bank,llvm::SmallVectorImpl<MCRegister>& order) const {
    order.clear();
    for (const MCRegister physical : RegClassInfo.getOrder((*MRI).getRegClass(reg))) {
        bool allowed=true;
        for (std::size_t k=0U;k<primaries_[bank].size();++k) {
            if (!saved_[bank][k] || !(*TRI).regsOverlap(primaries_[bank][k],physical)) continue;
            bool chosen=false;
            for (unsigned c=0U;c<chosen_m_[bank] && c<csr_order_[bank].size();++c)
                chosen=chosen || csr_order_[bank][c]==primaries_[bank][k];
            if (!chosen) allowed=false;
        }
        if (allowed) order.push_back(physical);
    }
}

// Whether a register is free on a set of a value's places: against the
// physical registers live there, the regions already given one, and the
// clobbers of the calls they are across.
bool Assignment::budget_free(const Planned& planned,const std::vector<std::uint32_t>& elements,const MCRegister physical,
                             const std::array<std::vector<std::vector<std::uint64_t>>,2>& occupied,
                             const std::uint32_t value) const {
    const unsigned bank=planned.bank;
    // The copies these places read: a register busy with one of them may be
    // shared.
    std::vector<const MachineInstr*> copies{};
    for (const std::uint32_t e : elements) {
        const Element& element=planned.elements[e];
        if (element.spot==Spot::node && element.instr && (*element.instr).isFullCopy()) copies.push_back(element.instr);
    }
    std::sort(copies.begin(),copies.end());
    for (std::size_t k=0U;k<primaries_[bank].size();++k) {
        if (!(*TRI).regsOverlap(primaries_[bank][k],physical)) continue;
        const std::vector<std::uint64_t>& bits=occupied[bank][k];
        for (const std::uint32_t e : elements) {
            const stx_budget::Place& place=planned.elements[e].place;
            for (std::uint32_t p=place.first;p<place.first+place.count;++p) {
                if (!((bits[p/64U]>>(p%64U))&1U)) continue;
                // Busy with a copy of this value, and no region holds it.
                const bool fixed_only=((busy_[bank][k][p/64U]>>(p%64U))&1U) &&
                                      !((marked_[bank][k][p/64U]>>(p%64U))&1U);
                if (fixed_only && primaries_[bank][k]==physical && shared_with(bank,static_cast<std::uint32_t>(k),p,value,copies))
                    continue;
                return false;
            }
        }
    }
    for (const std::uint32_t e : elements) {
        const stx_budget::Place& place=planned.elements[e].place;
        for (std::uint32_t p=place.first;p<place.first+place.count;++p) {
            if (!calls_[p/2U] || !(p&1U)) continue;
            for (const llvm::MachineOperand& operand : (*instrs_[p/2U]).operands()) {
                if (operand.isRegMask() && operand.clobbersPhysReg(physical)) return false;
            }
        }
    }
    return true;
}

void Assignment::budget_mark(const Planned& planned,const std::vector<std::uint32_t>& elements,const MCRegister physical,
                             std::array<std::vector<std::vector<std::uint64_t>>,2>& occupied) {
    const unsigned bank=planned.bank;
    for (std::size_t k=0U;k<primaries_[bank].size();++k) {
        if (!(*TRI).regsOverlap(primaries_[bank][k],physical)) continue;
        std::vector<std::uint64_t>& bits=occupied[bank][k];
        std::vector<std::uint64_t>& marks=marked_[bank][k];
        for (const std::uint32_t e : elements) {
            const stx_budget::Place& place=planned.elements[e].place;
            for (std::uint32_t p=place.first;p<place.first+place.count;++p) {
                bits[p/64U]|=std::uint64_t{1}<<(p%64U);
                marks[p/64U]|=std::uint64_t{1}<<(p%64U);
            }
        }
    }
}

struct Ordered {
    const std::vector<Element>* elements{};
    [[nodiscard]] bool operator()(const std::uint32_t a,const std::uint32_t b) const {
        const std::uint32_t pa=(*elements)[a].place.first;
        const std::uint32_t pb=(*elements)[b].place.first;
        if (pa!=pb) return pa<pb;
        return a<b;
    }
};

// Registers for the regions, top-down: those across calls first, then the
// root's, then each level's, on the points each covers. A region that finds
// no register over all of it is split along the line into parts that each
// find one, joined by a move where they meet (forced moves): a part keeps a
// neighbour's register where it is free. A place that finds no register at
// all, or a part that would need a move on a critical edge not split,
// records the region.
bool Assignment::budget_bind(std::vector<Region>& regions,std::vector<MCRegister>& chosen,unsigned& failed,const bool split) {
    chosen.assign(regions.size(),MCRegister());
    std::array<std::vector<std::vector<std::uint64_t>>,2> occupied=busy_;
    for (unsigned bank=0U;bank<2U;++bank) {
        marked_[bank].assign(busy_[bank].size(),std::vector<std::uint64_t>(busy_[bank].empty()?0U:busy_[bank][0].size(),0U));
    }
    for (std::uint32_t r=0U;r<regions.size();++r) {
        if (regions[r].elements.empty()) continue;
        const Region region=regions[r];
        const Planned& planned=planned_[region.value];
        const Register reg=Register::index2VirtReg(region.value);
        llvm::SmallVector<MCRegister,32> order{};
        budget_order(reg,planned.bank,order);
        llvm::SmallVector<MCRegister,4> hints{};
        for (const std::uint32_t e : region.elements) {
            const Element& element=planned.elements[e];
            if (element.spot!=Spot::node || !(*element.instr).isFullCopy()) continue;
            const Register a=(*element.instr).getOperand(0U).getReg();
            const Register b=(*element.instr).getOperand(1U).getReg();
            const Register other=a==reg?b:a;
            if (other.isPhysical()) {
                hints.push_back(other.asMCReg());
                continue;
            }
            // A virtual partner whose region at this copy has a register.
            if (!other.isVirtual() || other.virtRegIndex()>=planned_.size()) continue;
            const Planned& partner=planned_[other.virtRegIndex()];
            if (!partner.present) continue;
            for (std::uint32_t pe=0U;pe<partner.elements.size();++pe) {
                if (partner.elements[pe].spot!=Spot::node || partner.elements[pe].instr!=element.instr) continue;
                const std::uint32_t pr=partner.region[pe];
                if (pr!=0xffffffffU && pr<chosen.size() && chosen[pr]) hints.push_back(chosen[pr]);
            }
        }
        MCRegister found{};
        for (unsigned pass=0U;pass<2U && !found;++pass) {
            for (const MCRegister physical : order) {
                if (pass==0U) {
                    bool hinted=false;
                    for (const MCRegister hint : hints) hinted=hinted || hint==physical;
                    if (!hinted) continue;
                }
                if (!budget_free(planned,region.elements,physical,occupied,region.value)) continue;
                found=physical;
                break;
            }
        }
        if (found) {
            chosen[r]=found;
            budget_mark(planned,region.elements,found,occupied);
            continue;
        }
        if (!split) {
            failed=r;
            return false;
        }
        // Split along the line. Places joined by a critical edge that was
        // not split share one register: they form one atom, and the split
        // falls only between atoms.
        const std::uint32_t none=0xffffffffU;
        const std::uint32_t total=static_cast<std::uint32_t>(planned.elements.size());
        std::vector<std::uint8_t> inside(total,0U);
        for (const std::uint32_t e : region.elements) inside[e]=1U;
        std::vector<std::uint32_t> root_of(total,0U);
        for (std::uint32_t e=0U;e<total;++e) root_of[e]=e;
        for (const Link& link : planned.links) {
            if (!link.change.frozen || !inside[link.change.from] || !inside[link.change.to]) continue;
            const std::uint32_t a=find_root(root_of,link.change.from);
            const std::uint32_t b=find_root(root_of,link.change.to);
            if (a!=b) root_of[std::max(a,b)]=std::min(a,b);
        }
        std::vector<std::uint32_t> sorted=region.elements;
        std::sort(sorted.begin(),sorted.end(),Ordered{&planned.elements});
        std::vector<std::uint32_t> atom_index(total,none);
        std::vector<std::vector<std::uint32_t>> atoms{};
        for (const std::uint32_t e : sorted) {
            const std::uint32_t root=find_root(root_of,e);
            if (atom_index[root]==none) {
                atom_index[root]=static_cast<std::uint32_t>(atoms.size());
                atoms.push_back(std::vector<std::uint32_t>{});
            }
            atoms[atom_index[root]].push_back(e);
        }
        std::vector<std::uint32_t> part_of(total,none);
        std::vector<MCRegister> part_reg{};
        std::vector<std::vector<std::uint32_t>> part_elements{};
        for (const std::vector<std::uint32_t>& atom : atoms) {
            std::uint32_t joined=none;
            for (const Link& link : planned.links) {
                bool from_atom=false;
                bool to_atom=false;
                for (const std::uint32_t e : atom) {
                    from_atom=from_atom || link.change.from==e;
                    to_atom=to_atom || link.change.to==e;
                }
                if (from_atom==to_atom) continue;
                const std::uint32_t other=from_atom?link.change.to:link.change.from;
                const std::uint32_t part=part_of[other];
                if (part==none) continue;
                if (budget_free(planned,atom,part_reg[part],occupied,region.value)) {
                    joined=part;
                    break;
                }
            }
            if (joined==none) {
                MCRegister pick{};
                for (const MCRegister physical : order) {
                    if (budget_free(planned,atom,physical,occupied,region.value)) {
                        pick=physical;
                        break;
                    }
                }
                if (!pick) {
                    failed=r;
                    return false;
                }
                joined=static_cast<std::uint32_t>(part_reg.size());
                part_reg.push_back(pick);
                part_elements.push_back(std::vector<std::uint32_t>{});
            }
            for (const std::uint32_t e : atom) {
                part_of[e]=joined;
                part_elements[joined].push_back(e);
            }
            budget_mark(planned,atom,part_reg[joined],occupied);
        }
        for (const Link& link : planned.links) {
            const std::uint32_t a=part_of[link.change.from];
            const std::uint32_t b=part_of[link.change.to];
            if (a!=none && b!=none && a!=b) ++budget_counts_.forced;
        }
        regions[r].elements.clear();
        for (std::size_t k=0U;k<part_reg.size();++k) {
            Region part=region;
            part.elements=part_elements[k];
            regions.push_back(part);
            chosen.push_back(part_reg[k]);
        }
    }
    // Each place's region, after the splits.
    for (Planned& planned : planned_) {
        if (!planned.present) continue;
        std::fill(planned.region.begin(),planned.region.end(),0xffffffffU);
    }
    std::vector<unsigned> parts(planned_.size(),0U);
    for (std::uint32_t r=0U;r<regions.size();++r) {
        if (regions[r].elements.empty()) continue;
        Planned& planned=planned_[regions[r].value];
        for (const std::uint32_t e : regions[r].elements) planned.region[e]=r;
        ++parts[regions[r].value];
    }
    for (unsigned k=0U;k<planned_.size();++k) {
        if (planned_[k].present && parts[k]>1U) planned_[k].lowered=true;
    }
    return true;
}

// The instruction a change's code goes before, found once after any edge
// is split and before any code is inserted, so that changes at one place
// keep their order.
MachineBasicBlock::iterator Assignment::anchor_at(MachineBasicBlock& block,const Anchor& anchor) const {
    if (anchor.where==Where::before) return MachineBasicBlock::iterator(anchor.instr);
    const unsigned number=static_cast<unsigned>(block.getNumber());
    MachineInstr* found=anchor.where==Where::top?top_of_[number]:end_of_[number];
    if (!found) return block.end();
    return MachineBasicBlock::iterator(found);
}

// The code of the changes at one place, as one parallel copy.
bool Assignment::budget_emit(MachineBasicBlock& block,const MachineBasicBlock::iterator where,
                             const std::vector<std::uint32_t>& group,const std::vector<Emission>& emissions,
                             const std::vector<Register>& piece,const std::vector<MCRegister>& chosen,
                             std::vector<MachineInstr*>& inserted) {
    const llvm::TargetInstrInfo& info=*(*function_).getSubtarget().getInstrInfo();
    std::vector<std::uint32_t> moves{};
    for (const std::uint32_t g : group) {
        if (emissions[g].kind==Emitted::move) moves.push_back(g);
    }
    // Stores.
    for (const std::uint32_t g : group) {
        const Emission& emission=emissions[g];
        if (emission.kind!=Emitted::store) continue;
        const Planned& planned=planned_[emission.value];
        const Link& link=planned.links[emission.link];
        llvm::MachineInstrBuilder copy=llvm::BuildMI(block,where,llvm::DebugLoc(),info.get(llvm::TargetOpcode::COPY),emission.memory);
        copy.addReg(piece[planned.region[link.change.from]]);
        inserted.push_back(copy.getInstr());
        ++budget_counts_.stores;
    }
    // Moves: each one whose register no other waiting move reads.
    std::vector<std::uint8_t> left(moves.size(),1U);
    std::size_t remaining=moves.size();
    while (remaining) {
        std::size_t pick=moves.size();
        for (std::size_t i=0U;i<moves.size() && pick==moves.size();++i) {
            if (!left[i]) continue;
            const Emission& mine=emissions[moves[i]];
            const Planned& planned=planned_[mine.value];
            const MCRegister writes=chosen[planned.region[planned.links[mine.link].change.to]];
            bool read=false;
            for (std::size_t j=0U;j<moves.size();++j) {
                if (j==i || !left[j]) continue;
                const Emission& other=emissions[moves[j]];
                const Planned& theirs=planned_[other.value];
                const MCRegister reads=chosen[theirs.region[theirs.links[other.link].change.from]];
                if (writes && reads && (*TRI).regsOverlap(writes,reads)) read=true;
            }
            if (!read) pick=i;
        }
        if (pick==moves.size()) {
            if (tracing) llvm::errs()<<"  moves at one place form a cycle in "<<printMBBReference(block)<<'\n';
            ++budget_counts_.cycles;
            return false;
        }
        const Emission& emission=emissions[moves[pick]];
        const Planned& planned=planned_[emission.value];
        const Link& link=planned.links[emission.link];
        llvm::MachineInstrBuilder copy=llvm::BuildMI(block,where,llvm::DebugLoc(),info.get(llvm::TargetOpcode::COPY),
                                                     piece[planned.region[link.change.to]]);
        copy.addReg(piece[planned.region[link.change.from]]);
        inserted.push_back(copy.getInstr());
        budget_counts_.forced_weight+=static_cast<std::uint64_t>(visits_of(&block));
        left[pick]=0U;
        --remaining;
    }
    // Raisings and recomputations.
    for (const std::uint32_t g : group) {
        const Emission& emission=emissions[g];
        if (emission.kind!=Emitted::raise) continue;
        const Planned& planned=planned_[emission.value];
        const Link& link=planned.links[emission.link];
        const Register into=piece[planned.region[link.change.to]];
        if (planned.remat) {
            if (!emission.remat_from) return false;
            info.reMaterialize(block,where,into,0U,*emission.remat_from);
            MachineBasicBlock::iterator made=where;
            --made;
            inserted.push_back(&*made);
            ++budget_counts_.remats;
            budget_counts_.remat_weight+=static_cast<std::uint64_t>(link.change.raise);
        } else {
            llvm::MachineInstrBuilder copy=llvm::BuildMI(block,where,llvm::DebugLoc(),info.get(llvm::TargetOpcode::COPY),into);
            copy.addReg(emission.memory);
            inserted.push_back(copy.getInstr());
            ++budget_counts_.raises;
        }
    }
    return true;
}

// Whether a change carries code under the final residences.
[[nodiscard]] bool carries_code(const Planned& planned,const Link& link) {
    const std::uint32_t a=link.change.from;
    const std::uint32_t b=link.change.to;
    if (link.change.frozen) return false;
    if (planned.reg[a] && planned.reg[b] && planned.region[a]!=planned.region[b]) return true;
    if (planned.inv[a] && !planned.inv[b]) return true;
    return !planned.reg[a] && planned.reg[b];
}

// Critical edges are split only where some change puts code on them; the
// new block gets the edge's estimated visits. Then every change's place is
// resolved.
bool Assignment::budget_split_edges() {
    std::vector<Edge> edges{};
    llvm::DenseMap<std::pair<MachineBasicBlock*,MachineBasicBlock*>,MachineBasicBlock*> made{};
    for (const Planned& planned : planned_) {
        if (!planned.present || !planned.lowered) continue;
        for (const Link& link : planned.links) {
            if (!link.split || !carries_code(planned,link)) continue;
            const std::pair<MachineBasicBlock*,MachineBasicBlock*> key(link.edge_from,link.edge_to);
            if (made.contains(key)) continue;
            made[key]=nullptr;
            edges.push_back(Edge{link.edge_from,link.edge_to});
        }
    }
    if (!edges.empty()) {
        llvm::MachineDomTreeUpdater updater(dominators_,llvm::MachineDomTreeUpdater::UpdateStrategy::Lazy);
        for (const Edge& edge : edges) {
            const std::vector<unsigned> units=edge_units(*TRI,*edge.from,*edge.to);
            MachineBasicBlock* block=(*edge.from).SplitCriticalEdge(edge.to,*this,nullptr,&updater);
            if (!block) return false;
            recompute_units(*LIS,units);
            (*frequencies_).onEdgeSplit(*edge.from,*block,*probabilities_);
            made[std::pair<MachineBasicBlock*,MachineBasicBlock*>(edge.from,edge.to)]=block;
            ++local_.edges_split;
        }
        updater.flush();
        for (Planned& planned : planned_) {
            if (!planned.present) continue;
            for (Link& link : planned.links) {
                if (!link.split) continue;
                const std::pair<MachineBasicBlock*,MachineBasicBlock*> key(link.edge_from,link.edge_to);
                if (made.contains(key)) link.block=made.lookup(key);
            }
        }
    }
    const unsigned blocks=(*function_).getNumBlockIDs();
    top_of_.assign(blocks,nullptr);
    end_of_.assign(blocks,nullptr);
    for (MachineBasicBlock& block : *function_) {
        const unsigned number=static_cast<unsigned>(block.getNumber());
        const MachineBasicBlock::iterator top=block.SkipPHIsAndLabels(block.begin());
        if (top!=block.end()) top_of_[number]=&*top;
        const MachineBasicBlock::iterator end=block.getFirstTerminator();
        if (end!=block.end()) end_of_[number]=&*end;
    }
    return true;
}

// The residences as code. Each lowered value's regions become registers of
// their own, its operands go to the region of their instruction, a raising
// becomes a copy from its memory register (spilled below, so a reload) or
// LLVM's recomputation, a store a copy into the memory register. The
// original keeps its interval, which LLVM's spiller reads.
bool Assignment::budget_realize(const std::vector<Region>& regions,const std::vector<MCRegister>& chosen) {
    const llvm::TargetInstrInfo& info=*(*function_).getSubtarget().getInstrInfo();
    if (!budget_split_edges()) return false;
    std::vector<Register> piece(regions.size(),Register());
    std::vector<Register> memories{};
    std::vector<Register> changed{};
    std::vector<Register> fresh{};
    std::vector<MCRegister> fresh_phys{};
    std::vector<MachineInstr*> inserted{};
    std::vector<Emission> emissions{};
    std::vector<MachineInstr*> dropped{};
    for (unsigned k=0U;k<planned_.size();++k) {
        Planned& planned=planned_[k];
        if (!planned.present || !planned.lowered) continue;
        const Register reg=Register::index2VirtReg(k);
        const Register original=(*VRM).getOriginal(reg);
        for (std::uint32_t e=0U;e<planned.elements.size();++e) {
            const std::uint32_t r=planned.region[e];
            if (r==0xffffffffU || piece[r]) continue;
            piece[r]=(*MRI).cloneVirtualRegister(reg);
        }
        bool out=false;
        for (const std::uint8_t r : planned.reg) out=out || !r;
        Register memory{};
        if (!planned.remat && out) memory=(*MRI).cloneVirtualRegister(reg);
        (*VRM).grow();
        if (memory) (*VRM).setIsSplitFromReg(memory,original);
        // The recomputed definitions, read before any code moves.
        std::vector<const MachineInstr*> remat_from(planned.links.size(),nullptr);
        for (std::size_t l=0U;l<planned.links.size();++l) {
            const Link& link=planned.links[l];
            if (!planned.remat || planned.reg[link.change.from] || !planned.reg[link.change.to] || !link.block) continue;
            SlotIndex at=(*LIS).getMBBEndIdx(link.block);
            if (link.anchor.where==Where::before) at=(*LIS).getInstructionIndex(*link.anchor.instr);
            if (link.anchor.where==Where::top) at=(*LIS).getMBBStartIdx(link.block).getNextSlot();
            const LiveInterval& whole=(*LIS).getInterval(original);
            const llvm::VNInfo* value=whole.getVNInfoBefore(at);
            if (!value || (*value).isPHIDef()) return false;
            remat_from[l]=(*LIS).getInstructionFromIndex((*value).def);
            if (!remat_from[l]) return false;
        }
        llvm::SmallVector<llvm::MachineOperand*,16> operands{};
        for (llvm::MachineOperand& operand : (*MRI).reg_operands(reg)) operands.push_back(&operand);
        for (llvm::MachineOperand* operand : operands) {
            MachineInstr& user=*(*operand).getParent();
            if (user.isDebugInstr()) {
                (*operand).setReg(Register());
                continue;
            }
            std::uint32_t element=0xffffffffU;
            for (std::uint32_t e=0U;e<planned.elements.size();++e) {
                if (planned.elements[e].spot==Spot::node && planned.elements[e].instr==&user) element=e;
            }
            if (element==0xffffffffU) return false;
            // A definition the plan left out: it writes a register nothing
            // reads, and goes once the recomputations are made from it.
            const stx_budget::Place& place=planned.elements[element].place;
            if (planned.region[element]==0xffffffffU && !planned.reg[element] && planned.remat && place.def && !place.use &&
                place.drop>0 && (*operand).isDef()) {
                const Register left=(*MRI).cloneVirtualRegister(reg);
                (*operand).setReg(left);
                dropped.push_back(&user);
                continue;
            }
            if (planned.region[element]==0xffffffffU) return false;
            (*operand).setReg(piece[planned.region[element]]);
        }
        // The changes that carry code, emitted below by anchor.
        for (std::size_t l=0U;l<planned.links.size();++l) {
            const Link& link=planned.links[l];
            if (!carries_code(planned,link) || !link.block) continue;
            const std::uint32_t a=link.change.from;
            const std::uint32_t b=link.change.to;
            Emission emission{};
            emission.pass=link.cross?(link.at_top?0U:2U):1U;
            emission.value=k;
            emission.link=static_cast<std::uint32_t>(l);
            emission.memory=memory;
            emission.remat_from=remat_from[l];
            if (planned.inv[a] && !planned.inv[b]) {
                if (!memory || planned.region[a]==0xffffffffU) return false;
                emission.kind=Emitted::store;
                emissions.push_back(emission);
            }
            if (planned.reg[a] && planned.reg[b] && planned.region[a]!=planned.region[b]) {
                emission.kind=Emitted::move;
                emissions.push_back(emission);
            }
            if (!planned.reg[a] && planned.reg[b]) {
                emission.kind=Emitted::raise;
                emissions.push_back(emission);
            }
        }
        changed.push_back(reg);
        if (memory) memories.push_back(memory);
    }
    // By pass, then block, then place: at the top of a block an edge
    // reaches, inside blocks, at the end of a block an edge leaves. The
    // changes at one place are one parallel copy, as the plan and the
    // binding read them: stores first (they only read), then moves so that
    // no register is written while a move still reads it, then raisings and
    // recomputations (they only write).
    for (unsigned pass=0U;pass<3U;++pass) {
        for (MachineBasicBlock& block : *function_) {
            std::vector<std::uint32_t> here{};
            for (std::uint32_t i=0U;i<emissions.size();++i) {
                const Emission& emission=emissions[i];
                if (emission.pass!=pass || planned_[emission.value].links[emission.link].block!=&block) continue;
                here.push_back(i);
            }
            std::vector<std::uint8_t> done(here.size(),0U);
            for (std::size_t first=0U;first<here.size();++first) {
                if (done[first]) continue;
                const MachineBasicBlock::iterator where=
                    anchor_at(block,planned_[emissions[here[first]].value].links[emissions[here[first]].link].anchor);
                std::vector<std::uint32_t> group{};
                for (std::size_t j=first;j<here.size();++j) {
                    if (done[j]) continue;
                    const Emission& other=emissions[here[j]];
                    if (anchor_at(block,planned_[other.value].links[other.link].anchor)!=where) continue;
                    done[j]=1U;
                    group.push_back(here[j]);
                }
                if (!budget_emit(block,where,group,emissions,piece,chosen,inserted)) return false;
            }
        }
    }
    for (MachineInstr* instruction : inserted) (*LIS).InsertMachineInstrInMaps(*instruction);
    // The definitions left out, after the recomputations copied them.
    for (MachineInstr* definition : dropped) {
        (*LIS).RemoveMachineInstrFromMaps(*definition);
        (*definition).eraseFromParent();
        ++budget_counts_.dead;
    }
    (*VRM).grow();
    for (std::uint32_t r=0U;r<regions.size();++r) {
        if (!piece[r]) continue;
        (*VRM).setIsSplitFromReg(piece[r],(*VRM).getOriginal(Register::index2VirtReg(regions[r].value)));
    }
    // A recomputable value lowered right after its definition and read
    // there by nothing leaves that definition dead: it goes.
    // Removing one can leave the piece its move read without readers too,
    // so this runs until nothing changes.
    bool removed=true;
    for (std::size_t round=0U;removed && round<=regions.size();++round) {
    removed=false;
    for (std::uint32_t r=0U;r<regions.size();++r) {
        if (!piece[r] || !(*MRI).use_nodbg_empty(piece[r])) continue;
        llvm::SmallVector<MachineInstr*,4> dead{};
        bool removable=true;
        for (MachineInstr& definition : (*MRI).def_instructions(piece[r])) {
            // Its raisings and moves (copies the realization put there) or
            // a recomputable definition: nothing reads what they write.
            bool ours=false;
            for (const MachineInstr* made : inserted) ours=ours || made==&definition;
            const bool copy=ours && definition.isFullCopy();
            if (!copy && (!info.isTriviallyReMaterializable(definition) || definition.getNumDefs()!=1U)) removable=false;
            dead.push_back(&definition);
        }
        if (!removable) continue;
        for (MachineInstr* definition : dead) {
            for (MachineInstr*& made : inserted) {
                if (made==definition) made=nullptr;
            }
            (*LIS).RemoveMachineInstrFromMaps(*definition);
            (*definition).eraseFromParent();
            ++budget_counts_.dead;
        }
        piece[r]=Register();
        removed=true;
    }
    }
    // Intervals from the code.
    std::vector<Register> spill{};
    for (std::uint32_t r=0U;r<regions.size();++r) {
        if (!piece[r]) continue;
        (*MRI).clearKillFlags(piece[r]);
        LiveInterval& made=(*LIS).createAndComputeVirtRegInterval(piece[r]);
        llvm::SmallVector<LiveInterval*,4> parts{};
        (*LIS).splitSeparateComponents(made,parts);
        (*VRM).grow();
        fresh.push_back(piece[r]);
        fresh_phys.push_back(chosen[r]);
        for (const LiveInterval* part : parts) {
            (*VRM).setIsSplitFromReg((*part).reg(),(*VRM).getOriginal(piece[r]));
            fresh.push_back((*part).reg());
            fresh_phys.push_back(chosen[r]);
        }
    }
    for (const Register memory : memories) {
        (*MRI).clearKillFlags(memory);
        LiveInterval& made=(*LIS).createAndComputeVirtRegInterval(memory);
        llvm::SmallVector<LiveInterval*,4> parts{};
        (*LIS).splitSeparateComponents(made,parts);
        (*VRM).grow();
        spill.push_back(memory);
        for (const LiveInterval* part : parts) {
            (*VRM).setIsSplitFromReg((*part).reg(),(*VRM).getOriginal(memory));
            spill.push_back((*part).reg());
        }
    }
    for (const Register reg : changed) {
        llvm::SmallVector<Register,8> news{};
        for (std::uint32_t r=0U;r<regions.size();++r) {
            if (regions[r].value==reg.virtRegIndex() && piece[r]) news.push_back(piece[r]);
        }
        (*debug_).splitRegister(reg,news,*LIS);
    }
    if (tracing) {
        for (const Register reg : changed) {
            const Planned& planned=planned_[reg.virtRegIndex()];
            llvm::errs()<<"  labels of "<<llvm::printReg(reg,TRI)<<':';
            for (std::size_t e=0U;e<planned.elements.size();++e) {
                const Element& element=planned.elements[e];
                llvm::errs()<<' '<<e<<"=bb."<<element.block<<'/'<<static_cast<unsigned>(element.spot)<<'/'
                            <<static_cast<unsigned>(planned.reg[e])<<static_cast<unsigned>(planned.inv[e])<<"/r"
                            <<static_cast<int>(planned.region[e]);
            }
            llvm::errs()<<"\n  links:";
            for (const Link& link : planned.links)
                llvm::errs()<<' '<<link.change.from<<'>'<<link.change.to<<(link.change.frozen?"f":"")<<(link.cross?"x":"");
            llvm::errs()<<'\n';
        }
        for (std::uint32_t r=0U;r<regions.size();++r) {
            if (!piece[r]) continue;
            llvm::errs()<<"  region "<<r<<" of "<<llvm::printReg(Register::index2VirtReg(regions[r].value),TRI)<<" is "
                        <<llvm::printReg(piece[r],TRI)<<" elements";
            for (const std::uint32_t e : regions[r].elements) llvm::errs()<<' '<<e;
            llvm::errs()<<'\n';
        }
        (*function_).print(llvm::errs(),(*LIS).getSlotIndexes());
    }
    // Registers: values never lowered keep their own; regions take theirs.
    std::vector<Register> order{};
    std::vector<MCRegister> wanted{};
    for (std::uint32_t r=0U;r<regions.size();++r) {
        const Planned& planned=planned_[regions[r].value];
        if (planned.lowered) continue;
        order.push_back(Register::index2VirtReg(regions[r].value));
        wanted.push_back(chosen[r]);
    }
    for (std::size_t f=0U;f<fresh.size();++f) {
        order.push_back(fresh[f]);
        wanted.push_back(fresh_phys[f]);
    }
    aux_=std::make_unique<llvm::VirtRegAuxInfo>(*function_,*LIS,*VRM,*loops_,*frequencies_);
    (*aux_).calculateSpillWeightsAndHints();
    for (std::size_t k=0U;k<order.size();++k) {
        if (!budget_assign(order[k],wanted[k])) return false;
    }
    // The memory registers go to the stack: their copies become loads and
    // stores.
    llvm::LiveStacks& stacks=getAnalysis<llvm::LiveStacksWrapperLegacy>().getLS();
    const llvm::Spiller::RequiredAnalyses needs{*LIS,stacks,*dominators_,*frequencies_};
    spiller_.reset(llvm::createInlineSpiller(needs,*function_,*VRM,*aux_,Matrix));
    for (const Register memory : spill) {
        if (!(*LIS).hasInterval(memory) || (*MRI).reg_nodbg_empty(memory)) continue;
        LiveInterval& interval=(*LIS).getInterval(memory);
        llvm::SmallVector<Register,4> made{};
        llvm::LiveRangeEdit edit(&interval,made,*function_,*LIS,VRM,this,&DeadRemats);
        spiller().spill(edit,nullptr);
        restore_shrunk();
        for (const Register extra : made) {
            if (!(*LIS).hasInterval(extra) || (*MRI).reg_nodbg_empty(extra) || (*VRM).hasPhys(extra)) continue;
            ++budget_counts_.extra;
            if (!budget_assign(extra,MCRegister())) return false;
        }
    }
    return true;
}

// The register the binding chose if it is still free on the code's own
// interval, else the first free one the plan allows.
bool Assignment::budget_assign(const Register reg,const MCRegister wanted) {
    if (!(*LIS).hasInterval(reg) || (*MRI).reg_nodbg_empty(reg)) return true;
    LiveInterval& interval=(*LIS).getInterval(reg);
    if (interval.empty()) return true;
    if (wanted && (*Matrix).checkInterference(interval,wanted)==LiveRegMatrix::IK_Free) {
        (*Matrix).assign(interval,wanted);
        return true;
    }
    unsigned bank=0U;
    unsigned width=1U;
    if (!budget_bank_of((*MRI).getRegClass(reg),bank,width)) return false;
    llvm::SmallVector<MCRegister,32> order{};
    budget_order(reg,bank,order);
    for (const MCRegister physical : order) {
        if ((*Matrix).checkInterference(interval,physical)!=LiveRegMatrix::IK_Free) continue;
        (*Matrix).assign(interval,physical);
        ++budget_counts_.moved;
        return true;
    }
    if (tracing) {
        llvm::errs()<<"  no register for "<<llvm::printReg(reg,TRI)<<' '<<interval<<" wanted "<<llvm::printReg(wanted,TRI)<<'\n';
        for (const MCRegister physical : order) {
            const LiveRegMatrix::InterferenceKind kind=(*Matrix).checkInterference(interval,physical);
            llvm::errs()<<"    "<<llvm::printReg(physical,TRI)<<" kind "<<static_cast<unsigned>(kind);
            if (kind==LiveRegMatrix::IK_VirtReg) {
                for (const llvm::MCRegUnit unit : (*TRI).regunits(physical)) {
                    llvm::LiveIntervalUnion::Query& query=(*Matrix).query(interval,unit);
                    for (const LiveInterval* other : query.interferingVRegs()) llvm::errs()<<' '<<llvm::printReg((*other).reg(),TRI);
                }
            }
            llvm::errs()<<'\n';
        }
    }
    return false;
}

void Assignment::budget_line_counts(const llvm::MachineFunction& function,const char* status,const stx_budget::Cost lower,
                                    const stx_budget::Cost upper) const {
    if (!counting()) return;
    const BudgetCounts& c=budget_counts_;
    llvm::errs()<<"STX-BUDGET "<<function.getName()<<' '<<status<<" lower "<<lower<<" plan "<<upper<<" m_general "
                <<chosen_m_[0]<<" m_float "<<chosen_m_[1]<<" tries "<<c.tries<<" solves "<<c.solves<<" raises "<<c.raises
                <<" stores "<<c.stores<<" remats "<<c.remats<<" remat_weight "<<c.remat_weight<<" moved "<<c.moved
                <<" extra "<<c.extra<<" dead "<<c.dead<<" forced "<<c.forced<<" forced_weight "<<c.forced_weight<<" cycles "<<c.cycles<<" tiles "<<(tiles_.empty()?0U:tiles_.size()-1U)<<" flattened "<<local_.flattened
                <<" edges "<<local_.edges_split<<" entry_unsplit "<<local_.entry_unsplit;
    const stx_budget::Work& w=stx_budget::work();
    llvm::errs()<<" plan_a72 "<<upper_at_[0]<<" plan_m4 "<<upper_at_[1]<<" end "<<solving_end();
    llvm::errs()<<" us_curves "<<c.us_curves<<" us_root "<<c.us_root<<" us_down "<<c.us_down<<" us_bind "<<c.us_bind
                <<" us_realize "<<c.us_realize<<" cuts "<<w.cuts<<" flows "<<w.flows<<" phases "<<w.phases<<" scanned "
                <<w.scanned<<" nodes "<<w.nodes<<" biggest "<<w.biggest<<" kept "<<w.kept<<" failed_rounds "<<w.failed_rounds
                <<" failed_none "<<w.failed_none<<" failed_taken "<<w.failed_taken<<" improved "<<w.improved<<'\n';
}

// The next element from first, in the same block, that reads the value:
// its index, or the number of elements.
[[nodiscard]] std::uint32_t next_reader(const Planned& planned,const std::uint32_t first) {
    const std::uint32_t count=static_cast<std::uint32_t>(planned.elements.size());
    if (first>=count) return count;
    const unsigned block=planned.elements[first].block;
    for (std::uint32_t f=first;f<count && planned.elements[f].block==block;++f) {
        const Element& element=planned.elements[f];
        if (element.spot==Spot::node && element.place.use) return f;
    }
    return count;
}

// Instructions from a place to an element's use, at most far_away.
[[nodiscard]] std::uint32_t instructions_between(const std::uint32_t from_point,const std::uint32_t to_point) {
    if (to_point<=from_point) return 0U;
    return std::min<std::uint32_t>(far_away,(to_point-from_point)/2U);
}

// Each change priced at both ends by its kind, its block's visits and how
// near the value's next use is; the solve uses the solving end. A
// definition that may be left out costs, kept, its own op at its distance.
void Assignment::budget_price(Planned& planned) const {
    const std::uint32_t count=static_cast<std::uint32_t>(planned.elements.size());
    const unsigned solving=solving_end();
    for (Link& link : planned.links) {
        if (link.change.frozen) continue;
        const std::uint32_t b=link.change.to;
        const std::uint32_t f=next_reader(planned,b);
        std::uint32_t distance=far_away;
        if (f<count) {
            distance=instructions_between(planned.elements[b].place.first,planned.elements[f].place.first);
            if (link.at_end) distance=std::min<std::uint32_t>(far_away,distance+1U);
        }
        for (unsigned end=0U;end<ends;++end) {
            link.raise_at[end]=priced(planned.remat?Added::op:Added::reload,link.weight,distance,end);
            link.store_at[end]=priced(Added::store,link.weight,0U,end);
        }
        link.change.raise=link.raise_at[solving];
        link.change.store=link.store_at[solving];
    }
    for (std::uint32_t e=0U;e<count;++e) {
        Element& element=planned.elements[e];
        if (element.place.drop<=0) continue;
        const std::uint32_t f=next_reader(planned,e+1U);
        const std::uint32_t distance=f<count?instructions_between(element.place.first,planned.elements[f].place.first):far_away;
        for (unsigned end=0U;end<ends;++end)
            element.drop_at[end]=std::max<stx_budget::Cost>(1,priced(Added::op,element.place.drop,distance,end));
        element.place.drop=element.drop_at[solving];
    }
}

// The third version's whole run on one function.
bool Assignment::run_budget(llvm::MachineFunction& function,llvm::SlotIndexes& indexes) {
    budget_counts_=BudgetCounts{};
    upper_at_[0]=0;
    upper_at_[1]=0;
    stx_budget::work()=stx_budget::Work{};
    chosen_m_[0]=0U;
    chosen_m_[1]=0U;
    (void)build_tiles();
    const std::uint64_t work=static_cast<std::uint64_t>(tiles_.size())*static_cast<std::uint64_t>((*MRI).getNumVirtRegs());
    if (work>(std::uint64_t{1}<<24U)) {
        ++totals.left_size;
        budget_line_counts(function,"size",0,0);
        releaseMemory();
        return false;
    }
    probabilities_=&getAnalysis<llvm::MachineBranchProbabilityInfoWrapperPass>().getMBPI();
    frequencies_=&getAnalysis<llvm::MachineBlockFrequencyInfoWrapperPass>().getMBFI();
    debug_=&getAnalysis<llvm::LiveDebugVariablesWrapperLegacy>().getLDV();
    dominators_=&getAnalysis<llvm::MachineDominatorTreeWrapperPass>().getDomTree();
    // Nothing changes before the plan is chosen, neither a merge of copies
    // nor a split edge nor the numbering of slots (which sizes intervals for
    // greedy's weights): a function left to greedy reaches it as LLVM gives
    // it, the function greedy's price was taken on (rule 13: LLVM's choice
    // is the floor).
    const std::uint64_t merged=0U;
    const std::size_t before=instructions(function);
    map_blocks();
    budget_tree();
    budget_line();
    if (!budget_banks()) {
        ++totals.left_class;
        budget_line_counts(function,"class",0,0);
        releaseMemory();
        return true;
    }
    budget_fixed();
    const unsigned count=(*MRI).getNumVirtRegs();
    planned_.assign(count,Planned{});
    stamp_.assign((*function_).getNumBlockIDs(),0xffffffffU);
    stamp_now_=0U;
    std::uint64_t elements=0U;
    for (unsigned k=0U;k<count;++k) {
        const Register reg=Register::index2VirtReg(k);
        if ((*MRI).reg_nodbg_empty(reg) || !(*LIS).hasInterval(reg)) continue;
        budget_value(reg);
        if (!planned_[k].present) {
            ++totals.left_class;
            budget_line_counts(function,"class",0,0);
            releaseMemory();
            return true;
        }
        elements+=planned_[k].elements.size();
    }
    if (elements>(std::uint64_t{1}<<22U)) {
        ++totals.left_size;
        budget_line_counts(function,"size",0,0);
        releaseMemory();
        return true;
    }
    budget_lists();
    const std::uint32_t points=static_cast<std::uint32_t>(2U*instrs_.size());
    penalty_[0].assign(points,0);
    penalty_[1].assign(points,0);
    stx_budget::Cost lower=0;
    stx_budget::Cost upper=0;
    std::vector<Region> regions{};
    std::vector<MCRegister> chosen{};
    bool bound=false;
    for (unsigned attempt=0U;attempt<4U && !bound;++attempt) {
        ++budget_counts_.tries;
        for (Planned& planned : planned_) {
            if (!planned.present) continue;
            std::fill(planned.reg.begin(),planned.reg.end(),1U);
            std::fill(planned.inv.begin(),planned.inv.end(),1U);
            std::fill(planned.decided.begin(),planned.decided.end(),0U);
            std::fill(planned.proposed_reg.begin(),planned.proposed_reg.end(),1U);
            std::fill(planned.proposed_inv.begin(),planned.proposed_inv.end(),1U);
        }
        if (attempt==0U) {
            curves_.assign(tiles_.size(),Curves{});
            warm_root_[0].clear();
            warm_root_[1].clear();
            warm_down_.clear();
            warm_down_.resize(2U*tiles_.size());
        }
        stx_budget::Cost tried_lower=0;
        const bool planned_ok=budget_plan(tried_lower,upper,attempt>0U);
        // The bound reported is the first try's: the retries solve a model
        // with lower budgets, and only the first is over every m.
        if (attempt==0U) lower=tried_lower;
        // Greedy's allocation of this same function, priced in the same
        // terms, where the declared input has it: if it costs no more than
        // the plan, the function is left to greedy unchanged.
        // A retry's plan is compared again: it can cost more than the first.
        // The plan is kept only where it costs no more than greedy at either
        // end and less at one: never worse on the lesser core or the M4.
        std::array<stx_budget::Cost,2> greedy_cost{};
        const bool keep_greedy=planned_ok && greedy_price(function,greedy_cost) &&
                               (greedy_cost[0]<upper_at_[0] || greedy_cost[1]<upper_at_[1] ||
                                (greedy_cost[0]==upper_at_[0] && greedy_cost[1]==upper_at_[1]));
        if (keep_greedy) {
            ++totals.budget_greedy_cheaper;
            budget_line_counts(function,"greedy",lower,upper);
            releaseMemory();
            return true;
        }
        if (!planned_ok) {
            ++totals.budget_plan_failed;
            budget_line_counts(function,"plan",lower,0);
            releaseMemory();
            return true;
        }
        budget_regions(regions);
        unsigned failed=0U;
        // The plan is solved again with a unit less where a region found no
        // register; only the last try splits regions with forced moves.
        const std::chrono::steady_clock::time_point binding=std::chrono::steady_clock::now();
        bound=budget_bind(regions,chosen,failed,attempt==3U);
        budget_counts_.us_bind+=since(binding);
        if (bound) break;
        // The count fitted but no register did: one unit less there, and
        // the whole plan again.
        const Region& region=regions[failed];
        const Planned& planned=planned_[region.value];
        for (const std::uint32_t e : region.elements) {
            const stx_budget::Place& place=planned.elements[e].place;
            for (std::uint32_t p=place.first;p<place.first+place.count;++p) penalty_[planned.bank][p]+=1;
        }
    }
    if (!bound) {
        ++totals.budget_binding_failed;
        budget_line_counts(function,"binding",lower,upper);
        releaseMemory();
        return true;
    }
    owner.handled=true;
    indexes.packIndexes();
    const std::chrono::steady_clock::time_point realizing=std::chrono::steady_clock::now();
    const bool realized=budget_realize(regions,chosen);
    budget_counts_.us_realize+=since(realizing);
    if (!realized) {
        abandon(function,before,merged);
        owner.handled=false;
        owner.abandoned=true;
        budget_line_counts(function,"assign",lower,upper);
        releaseMemory();
        return true;
    }
    postOptimization();
    restore_shrunk();
    ++totals.handled;
    totals.budget_lower+=static_cast<std::int64_t>(lower);
    totals.budget_plan+=static_cast<std::int64_t>(upper);
    budget_line_counts(function,"ok",lower,upper);
    if (verifying()) function.verify(LIS,&indexes,"After Priroda's budget",&llvm::errs());
    releaseMemory();
    return true;
}

bool Assignment::runOnMachineFunction(llvm::MachineFunction& function) {
    function_=&function;
    owner.registers=&function.getRegInfo();
    owner.handled=false;
    owner.abandoned=false;
    owner.loops=by_loops();
    owner.budget=by_budget();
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
    if (by_budget()) return run_budget(function,indexes);
    // Price: LLVM's greedy as it is, priced by the report.
    if (mode()==Mode::price) {
        releaseMemory();
        return false;
    }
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
        if (by_budget()) {
            llvm::errs()<<" plan_failed "<<t.budget_plan_failed<<" binding_failed "<<t.budget_binding_failed
                        <<" greedy_cheaper "<<t.budget_greedy_cheaper
                        <<" budget_lower "<<t.budget_lower<<" budget_plan "<<t.budget_plan;
        }
        llvm::errs()<<'\n';
    }
    totals=Totals{};
    return false;
}

// Recomputable instructions, weighted by visits: counted before and after
// allocation, their difference is the recomputations an allocator added
// (LLVM's spiller rematerializes without marking what it made). Pointer
// identity is not used: a freed instruction's memory can be reused.
// Instructions from one to the first in its block that reads what it
// writes (its first def), at most far_away.
[[nodiscard]] std::uint32_t reader_distance(const MachineInstr& instruction,const Register written,
                                            const llvm::TargetRegisterInfo& info) {
    if (!written) return far_away;
    std::uint32_t distance=0U;
    MachineBasicBlock::const_iterator at=std::next(MachineBasicBlock::const_iterator(instruction));
    const MachineBasicBlock& block=*instruction.getParent();
    for (;at!=block.end() && distance<far_away;++at) {
        if ((*at).isDebugInstr()) continue;
        const bool reads=written.isVirtual()?(*at).readsVirtualRegister(written):(*at).readsRegister(written,&info);
        if (reads) return distance;
        ++distance;
    }
    return far_away;
}

// Recomputable instructions, each priced as an op at its distance from its
// reader, at both ends: counted before and after allocation, their
// difference is the recomputation an allocator added or left out (LLVM's
// spiller marks none). Pointer identity is not used: a freed instruction's
// memory can be reused.
[[nodiscard]] std::array<std::int64_t,2> priced_recomputable(const llvm::MachineFunction& function,
                                                             const llvm::MachineBlockFrequencyInfo& frequencies) {
    const llvm::TargetInstrInfo& info=*function.getSubtarget().getInstrInfo();
    const llvm::TargetRegisterInfo& registers=*function.getSubtarget().getRegisterInfo();
    std::array<std::int64_t,2> total{};
    for (const MachineBasicBlock& block : function) {
        const double relative=frequencies.getBlockFreqRelativeToEntryBlock(&block);
        const std::int64_t scale=static_cast<std::int64_t>(relative*256.0+0.5);
        for (const MachineInstr& instruction : block) {
            if (instruction.isDebugInstr() || instruction.isCopy() || instruction.getNumDefs()!=1U) continue;
            const llvm::MachineOperand& def=instruction.getOperand(0U);
            if (!def.isReg() || !def.getReg().isVirtual()) continue;
            if (!info.isTriviallyReMaterializable(instruction)) continue;
            const std::uint32_t distance=reader_distance(instruction,def.getReg(),registers);
            for (unsigned end=0U;end<ends;++end) total[end]+=priced(Added::op,scale,distance,end);
        }
    }
    return total;
}

struct Recorded {
    const llvm::MachineRegisterInfo* registers{};
    std::array<std::int64_t,2> recomputable{};
};
thread_local Recorded recorded{};

class Recorder final : public llvm::MachineFunctionPass {
public:
    static char ID;
    Recorder();
    [[nodiscard]] llvm::StringRef getPassName() const override { return "Priroda register recorder"; }
    void getAnalysisUsage(llvm::AnalysisUsage& usage) const override {
        usage.addRequired<llvm::MachineBlockFrequencyInfoWrapperPass>();
        usage.setPreservesAll();
        llvm::MachineFunctionPass::getAnalysisUsage(usage);
    }
    bool runOnMachineFunction(llvm::MachineFunction& function) override {
        recorded.registers=&function.getRegInfo();
        recorded.recomputable=priced_recomputable(function,getAnalysis<llvm::MachineBlockFrequencyInfoWrapperPass>().getMBFI());
        return false;
    }
};

char Recorder::ID=0;

void* register_recorder(llvm::PassRegistry& registry) {
    llvm::initializeMachineBlockFrequencyInfoWrapperPassPass(registry);
    llvm::PassInfo* info=new llvm::PassInfo("Priroda register recorder","priroda-register-recorder",&Recorder::ID,
                                            llvm::PassInfo::NormalCtor_t(llvm::callDefaultCtor<Recorder>),false,false);
    registry.registerPass(*info,true);
    return info;
}

void initialize_recorder() {
    static void* const done=register_recorder(*llvm::PassRegistry::getPassRegistry());
    (void)done;
}

Recorder::Recorder() : llvm::MachineFunctionPass(ID) {
    initialize_recorder();
}

// With STX_REGISTERS_PRICES naming a directory, each function's price goes
// to one file per module there: the declared input the third version reads
// back as STX_REGISTERS_GREEDY_PRICES.
void write_price(const llvm::MachineFunction& function,const std::array<std::int64_t,2>& price) {
    const char* folder=std::getenv("STX_REGISTERS_PRICES");
    if (!folder || !*folder) return;
    const std::string source=(*function.getFunction().getParent()).getSourceFileName();
    std::string name=source;
    for (char& c : name) {
        if (c=='/' || c=='\\') c='_';
    }
    std::error_code failure{};
    llvm::raw_fd_ostream out(std::string(folder)+"/"+name+".prices",failure,llvm::sys::fs::OF_Append);
    if (failure) llvm::report_fatal_error("cannot write the price file");
    out<<source<<'\t'<<function.getName()<<'\t'<<price[0]<<'\t'<<price[1]<<'\n';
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
        if (counting()) moves_line(llvm::errs());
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
    // The terms priced at both ends: spills, reloads, copies.
    std::array<std::int64_t,2> spill_at{};
    std::array<std::int64_t,2> reload_at{};
    std::array<std::int64_t,2> copy_at{};
    for (const MachineBasicBlock& block : function) {
        const Tally before=tally;
        const double weight=frequencies.getBlockFreqRelativeToEntryBlock(&block);
        const std::int64_t visits=static_cast<std::int64_t>(weight*256.0+0.5);
        for (const MachineInstr& instruction : block) {
            const std::optional<llvm::DestSourcePair> copy=instructions.isCopyInstr(instruction);
            if (copy) {
                const llvm::MachineOperand& into=*(*copy).Destination;
                const llvm::MachineOperand& from=*(*copy).Source;
                if (into.getReg().isVirtual() || from.getReg().isVirtual()) {
                    if (assigned(map,info,into)!=assigned(map,info,from)) {
                        ++tally.copies;
                        const std::uint32_t distance=reader_distance(instruction,into.getReg(),info);
                        for (unsigned end=0U;end<ends;++end) copy_at[end]+=priced(Added::move,visits,distance,end);
                    }
                }
                continue;
            }
            int slot=0;
            const Register loaded=instructions.isLoadFromStackSlot(instruction,slot);
            if (loaded && frame.isSpillSlotObjectIndex(slot)) {
                ++tally.reloads;
                const std::uint32_t distance=reader_distance(instruction,loaded,info);
                for (unsigned end=0U;end<ends;++end) reload_at[end]+=priced(Added::reload,visits,distance,end);
                continue;
            }
            if (instructions.isStoreToStackSlot(instruction,slot) && frame.isSpillSlotObjectIndex(slot)) {
                ++tally.spills;
                for (unsigned end=0U;end<ends;++end) spill_at[end]+=priced(Added::store,visits,0U,end);
                continue;
            }
            llvm::SmallVector<const llvm::MachineMemOperand*,2> accesses{};
            if (instructions.hasLoadFromStackSlot(instruction,accesses) && any_spill_slot(frame,accesses)) {
                tally.folded_reloads+=accesses.size();
                // Folded into its reader: the whole latency waits.
                for (unsigned end=0U;end<ends;++end)
                    reload_at[end]+=static_cast<std::int64_t>(accesses.size())*priced(Added::reload,visits,0U,end);
                continue;
            }
            accesses.clear();
            if (instructions.hasStoreToStackSlot(instruction,accesses) && any_spill_slot(frame,accesses)) {
                tally.folded_spills+=accesses.size();
                for (unsigned end=0U;end<ends;++end)
                    spill_at[end]+=static_cast<std::int64_t>(accesses.size())*priced(Added::store,visits,0U,end);
            }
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
    if (mine && owner.handled) who=owner.budget?"budget":owner.loops?"loops":"own";
    if (mine && owner.abandoned) who="abandoned";
    std::string text{};
    llvm::raw_string_ostream line(text);
    line<<"STX-ALLOC "<<who<<' '<<function.getName()<<' '<<tally.copies<<' '<<tally.spills<<' '<<tally.reloads<<' '
        <<tally.folded_spills<<' '<<tally.folded_reloads<<' '<<tally.weighted_copies<<' '<<tally.weighted_spills<<' '
        <<tally.weighted_reloads;
    // The terms the third version's plan and bound use: spills, reloads,
    // recomputations, and a save and a restore per callee-saved register the
    // allocator gave a value (registers written for other reasons, such as
    // the link register by a call, are written whichever allocator ran).
    const bool same=recorded.registers==&registers;
    const std::array<std::int64_t,2> after=priced_recomputable(function,frequencies);
    std::array<std::int64_t,2> remat_at{};
    for (unsigned end=0U;end<ends;++end) remat_at[end]=same?after[end]-recorded.recomputable[end]:0;
    // The return address register is saved anyway in a function that
    // calls: it counts only in a leaf.
    std::int64_t allocated=0;
    const MCRegister returns=calls_out(function)?info.getRARegister():MCRegister();
    const llvm::MCPhysReg* walk=registers.getCalleeSavedRegs();
    while (walk && *walk) {
        if (matrix.isPhysRegUsed(MCRegister(*walk)) && MCRegister(*walk)!=returns) ++allocated;
        ++walk;
    }
    // The price at each end, in 256ths of a cycle per entry: spills, reloads,
    // recomputations added less left out (below zero where more were left
    // out), saves. Copies are priced apart: the plan does not choose the
    // copies the program has.
    std::array<std::int64_t,2> price_at{};
    for (unsigned end=0U;end<ends;++end)
        price_at[end]=spill_at[end]+reload_at[end]+remat_at[end]+allocated*priced(Added::save,256,0U,end);
    const unsigned solving=solving_end();
    line<<" remat "<<remat_at[solving]<<" allocated_csr "<<allocated<<" price "<<price_at[solving];
    const char* names[2]={"a72","m4"};
    for (unsigned end=0U;end<ends;++end) {
        line<<" price_"<<names[end]<<' '<<price_at[end]<<" spill_"<<names[end]<<' '<<spill_at[end]<<" reload_"<<names[end]<<' '
            <<reload_at[end]<<" remat_"<<names[end]<<' '<<remat_at[end]<<" save_"<<names[end]<<' '
            <<allocated*priced(Added::save,256,0U,end)<<" copy_"<<names[end]<<' '<<copy_at[end];
    }
    line<<" csr";
    write_price(function,price_at);
    const llvm::MCPhysReg* saved=registers.getCalleeSavedRegs();
    while (saved && *saved) {
        const MCRegister reg(*saved);
        if (registers.isPhysRegModified(reg) || matrix.isPhysRegUsed(reg)) line<<' '<<info.getName(reg);
        ++saved;
    }
    line<<'\n';
    line.flush();
    if (counting()) llvm::errs()<<text;
    return false;
}

// Registered at start-up so that llc's -start-before and -run-pass can name
// the passes before any pipeline exists.
struct Registration {
    Registration() {
        initialize_assignment();
        initialize_report();
        initialize_recorder();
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
    return (counting() || pricing()) && machine.getTargetTriple().isAArch64();
}

llvm::FunctionPass* create_register_recorder() {
    llvm::FunctionPass* pass=new Recorder();
    return pass;
}

llvm::FunctionPass* create_register_report() {
    llvm::FunctionPass* pass=new Report();
    return pass;
}
} // namespace stx_llvm
