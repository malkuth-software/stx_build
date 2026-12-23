#include "ready_bridge.hpp"
#include "boundary.hpp"
#include "study.hpp"
#include <llvm/ADT/DenseMap.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/CodeGen/LiveIntervals.h>
#include <llvm/CodeGen/PseudoSourceValue.h>
#include <llvm/CodeGen/TargetLowering.h>
#include <llvm/CodeGen/MachineScheduler.h>
#include <llvm/CodeGen/TargetInstrInfo.h>
#include <llvm/CodeGen/TargetRegisterInfo.h>
#include <llvm/Support/ErrorHandling.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace stx_llvm {
namespace {
using namespace stx_priroda;
using namespace stx_priroda::dispatch;
using llvm::SDep;
using llvm::SUnit;
using llvm::MachineInstr;
using Dag=llvm::ScheduleDAGMILive;

enum class Mode { off, observe, live, audit };
enum class Input { priced, opaque, size, order };
[[nodiscard]] Mode configuration() noexcept {
    const char* raw=std::getenv("STX_READY");
    if (!raw) return Mode::off;
    const std::string_view mode(raw);
    if (mode=="live") return Mode::live;
    if (mode=="audit") return Mode::audit;
    if (mode=="observe") return Mode::observe;
    return Mode::off;
}

struct Totals {
    Count picks{};
    Count choices{};
    Count changed_first{};
    Count memory{};
    Count alias{};
    Count predicates{};
    Count generic{};
    Count signals{};
    Count open_signals{};
    Count strays{};
    Count links{};
};

// The two permutations live in one reusable array. Only the active
// prefix is read. Give this record a bridge-local type so its storage
// routines cannot be shared with a differently instrumented LLVM vector.
struct Position {
    Count ordinal{};
    Count site{};
};

// The physical value names are LLVM's. Each definition gets its own
// local version. Membership is based on aliasing a representative
// integer or packed class, without a CPU list or opcode table.
struct Local {
    llvm::Register reg{};
    Bank bank{};
    Version value{};
    // The last definition in the region, or absent for an incoming value.
    Count producer{stx_gate::absent};
};

// A value that regions further down in the same block wait for.
struct Owed {
    Demand demand{};
    bool set{};
};

// Names and numbers, not addresses, which another function may reuse.
struct Place {
    std::string name{};
    unsigned function{};
    int block{-1};
};

// Where the number of live virtual registers changes, over one function in
// its order of instructions. Scheduling moves an instruction within its
// region only, so the count at the start of a region stays right.
struct Turn {
    llvm::SlotIndex at{};
    Bank bank{};
    bool starts{};
};
struct Earlier {
    [[nodiscard]] bool operator()(const Turn& a,const Turn& b) const noexcept { return a.at<b.at; }
};

struct File {
    const llvm::TargetRegisterClass* integer{};
    const llvm::TargetRegisterClass* vector{};
};

[[nodiscard]] File classes(const Dag& dag) {
    const llvm::TargetLowering& target=*dag.MF.getSubtarget().getTargetLowering();
    File out{};
    if (target.isTypeLegal(llvm::MVT::i64)) out.integer=target.getRegClassFor(llvm::MVT::i64);
    if (target.isTypeLegal(llvm::MVT::v4i32)) out.vector=target.getRegClassFor(llvm::MVT::v4i32);
    return out;
}

[[nodiscard]] Bank identify(const Dag& dag,const File& banks,const llvm::Register reg) {
    const llvm::TargetRegisterClass* rc=dag.MRI.getRegClassOrNull(reg);
    if (!rc || !(*rc).getNumRegs()) return Bank::unknown;
    const llvm::MCRegister first=(*rc).getRegister(0U);
    for (llvm::MCRegAliasIterator alias(first,dag.TRI,true);alias.isValid();++alias) {
        if (banks.integer && (*banks.integer).contains(*alias)) return Bank::integer;
        if (banks.vector && (*banks.vector).contains(*alias)) return Bank::vector;
    }
    return Bank::unknown;
}

// A demand becomes the one number the clock ranks by. Where the longest is
// not known, the least is the only number there is.
[[nodiscard]] Count ranked(const Demand& demand) noexcept {
    const Tick value=demand.most.value_or(demand.least);
    return static_cast<Count>(std::min<Tick>(value,Count{1U}<<20U));
}

struct RegisterStream {
    // Regions of a block are scheduled from its end to its start. By the
    // time one is planned, everything after it in the block has been.
    Place place{};
    std::vector<Turn> turns{};
    std::vector<Pressure> live{};
    std::vector<Owed> owed{};
    std::vector<Count> marked{};
    Downstream beyond{};
    // Some demand on this region has no known longest.
    bool open{};
    std::vector<Local> slots{};
    std::vector<Count> touched{};
    Count versions{};

    // One pass over actual machine operands, after instruction selection.
    // Slot capacity is reused across regions. Reset only the touched names.
    void prepare(const Dag& dag,stx_gate::Planner& planner,const Count operands) {
        const Count names=dag.MRI.getNumVirtRegs();
        if (names>slots.size()) slots.resize(names);
        touched.reserve(operands);
        touched.clear();
        versions=0U;
        const File banks=classes(dag);
        if (!stx_gate::study().two_starts) planner.carried(passing(dag,banks));
        for (const SUnit& unit : dag.SUnits) {
            const Site site{unit.NodeNum};
            const MachineInstr& mi=*unit.getInstr();
            // The incoming name on a read-modify-write is still the
            // previous version. Collect all reads before definitions.
            for (const llvm::MachineOperand& op : mi.operands()) {
                if (!op.isReg() || !op.readsReg() || !op.getReg().isVirtual()) continue;
                const llvm::Register reg=op.getReg();
                const Count id=reg.virtRegIndex();
                Local& slot=slots[id];
                if (!slot.reg) {
                    slot.reg=reg;
                    slot.bank=identify(dag,banks,reg);
                    slot.value=planner.incoming(slot.bank);
                    touched.push_back(id);
                    ++versions;
                }
                planner.read(site,slot.value);
            }
            for (const llvm::MachineOperand& op : mi.operands()) {
                if (!op.isReg() || !op.isDef() || !op.getReg().isVirtual()) continue;
                const llvm::Register reg=op.getReg();
                const Count id=reg.virtRegIndex();
                Local& slot=slots[id];
                if (!slot.reg) {
                    slot.reg=reg;
                    slot.bank=identify(dag,banks,reg);
                    touched.push_back(id);
                }
                slot.value=planner.define(site,slot.bank);
                slot.producer=site.index;
                ++versions;
            }
        }
        // A value live at the outgoing cut remains charged even when
        // we issue its last local read. Never request a new interval.
        const llvm::LiveIntervals* intervals=dag.getLIS();
        const MachineInstr& last=*dag.SUnits.back().getInstr();
        llvm::SlotIndex exit{};
        if (intervals) exit=(*intervals).getInstructionIndex(last).getDeadSlot();
        const llvm::MachineBasicBlock& home=*last.getParent();
        for (const Count id : touched) {
            Local& slot=slots[id];
            const bool known=intervals && (*intervals).hasInterval(slot.reg);
            if (!known || (*intervals).getInterval(slot.reg).liveAt(exit)) {
                planner.retain(slot.value);
                const bool leaves=!known ||
                    (*intervals).isLiveOutOfMBB((*intervals).getInterval(slot.reg),&home);
                if (slot.producer!=stx_gate::absent) charge(id,Site{slot.producer},leaves);
            }
            slot=Local{};
        }
    }

    // Counts the live registers of a function once.
    void survey(const Dag& dag);
    [[nodiscard]] Pressure at_start(const Dag& dag) const;
    // Live at the start of the region and not read in it.
    [[nodiscard]] Pressure passing(const Dag& dag,const File& banks);
    void enter(const Dag& dag);
    void demand(Site site,const Demand& amount);
    // The demand on a value the region leaves behind: from the regions
    // after it, already planned, and from beyond the block.
    void charge(Count id,Site producer,bool leaves);
    // Afterwards, what this region in turn demands of the ones before it.
    void settle(const Dag& dag,bool priced);
};

// An access LLVM can describe by one base and an offset.
struct Access {
    const llvm::MachineOperand* base{};
    std::int64_t offset{};
    std::uint64_t bytes{};
    Count site{};
    bool store{};
    bool frame{};
    unsigned id{};
};
struct ByPlace {
    [[nodiscard]] bool operator()(const Access& a,const Access& b) const noexcept {
        if (a.store!=b.store) return b.store;
        if (a.frame!=b.frame) return b.frame;
        if (a.id!=b.id) return a.id<b.id;
        if (a.offset!=b.offset) return a.offset<b.offset;
        return a.site<b.site;
    }
};

// A route that breaks an edge stops the compiler.
[[noreturn]] void illegal_route(const char* reason) {
    llvm::report_fatal_error(reason);
}

struct State {
    const Mode mode{configuration()};
    const bool log{mode==Mode::observe || mode==Mode::audit};
    const bool guide{mode==Mode::live || mode==Mode::audit};
    Dag* owner{};
    stx_gate::Planner planner{stx_gate::study().astra?stx_gate::Source::planner:stx_gate::Source::slide,illegal_route};
    stx_gate::Decision decision{};
    std::vector<Position> positions{};
    // Looked up by address and never iterated.
    llvm::DenseMap<std::pair<const void*,std::int64_t>,Count> lines{};
    // The order to follow, each site's place in it, and the picks made.
    std::vector<Count> route{};
    std::vector<Count> rank{};
    std::vector<Count> picked{};
    Count next{};
    // LLVM would not release the plan's next instruction. What is left
    // follows the incoming order.
    bool abandoned{};
    RegisterStream registers{};
    std::vector<Access> accesses{};
    Input input{Input::opaque};
    Totals count{};
    // The region follows the route. A region whose plan did not win is
    // LLVM's to order, unless the study keep-incoming keeps it as it came.
    bool follows{};
    const bool keeps_llvm{!stx_gate::study().keep_incoming};
};

thread_local State state{};

[[nodiscard]] bool member(const Dag& dag,const SUnit* su) noexcept {
    const bool found=su && (*su).NodeNum<dag.SUnits.size() && &dag.SUnits[(*su).NodeNum]==su;
    return found;
}

[[nodiscard]] bool carries_time(const SDep& edge) noexcept {
    const bool data=edge.getKind()==SDep::Data || edge.isNormalMemory();
    return data;
}

// Use one common 64-byte accounting unit. No attempt to identify the
// cache state. A known read gets one extra tick per unit in the second
// clock. Unknown, ordered and mixed accesses have no numerical price.
[[nodiscard]] Input service(const Dag& dag,const MachineInstr& mi,Service& out) {
    // LLVM has already constrained implicit effects and traps. A known
    // transform keeps its price even if its operands are implicit.
    if (mi.isBundled() || mi.isCall() || mi.isTerminator() || mi.isInlineAsm())
        return Input::opaque;
    if (mi.mayLoadOrStore()) {
        if (mi.memoperands().size()!=1U) return Input::size;
        const llvm::MachineMemOperand& m=**mi.memoperands_begin();
        if (mi.hasOrderedMemoryRef() || m.isAtomic() || m.isVolatile() ||
            (mi.mayLoad() && mi.mayStore())) return Input::opaque;
        const llvm::LocationSize width=m.getSize();
        if (!width.hasValue() || !width.isPrecise() || width.isScalable()) return Input::size;
        const Tick bytes=width.getValue().getFixedValue();
        if (!bytes || bytes>Tick{std::numeric_limits<Count>::max()/4U}*64U) return Input::size;
        const Count lines=static_cast<Count>(1U+(bytes-1U)/64U);
        out=mi.mayLoad()?Service{Lane::memory,4U*lines,lines,0U}:Service{Lane::memory,lines,0U,0U};
        return Input::priced;
    }
    const llvm::StringRef op=(*dag.TII).getName(mi.getOpcode());
    if (op.starts_with("MUL") || op.starts_with("IMUL") || op.starts_with("MADD") ||
        op.starts_with("MSUB") || op.starts_with("SMUL") || op.starts_with("UMUL"))
        out=Service{Lane::product,3,0,0};
    else if (op.starts_with("SDIV") || op.starts_with("UDIV") || op.starts_with("IDIV") ||
             op.starts_with("DIV")) out=Service{Lane::product,12,0,0};
    else out=Service{};
    return Input::priced;
}

// Exit predecessors include ordinary live-outs. Only a producer of
// an actual branch input gets a small additional downstream demand.
void describe_exit(const Dag& dag) {
    const MachineInstr* end=dag.ExitSU.getInstr();
    if (!end || !(*end).isConditionalBranch()) return;
    for (const llvm::MachineOperand& operand : (*end).operands()) {
        if (!operand.isReg() || !operand.readsReg() || !operand.getReg()) continue;
        for (const SDep& e : dag.ExitSU.Preds) {
            if (!e.isAssignedRegDep() || !member(dag,e.getSUnit())) continue;
            if (!(*dag.TRI).regsOverlap(operand.getReg(),e.getReg())) continue;
            const Count index=(*e.getSUnit()).NodeNum;
            Service& cost=state.planner.service(Site{index});
            cost.demand=std::max(cost.demand,1U);
            ++state.count.predicates;
        }
    }
}

void RegisterStream::demand(const Site site,const Demand& amount) {
    Service& cost=state.planner.service(site);
    cost.demand=std::max(cost.demand,ranked(amount));
    ++state.count.signals;
    if (amount.most) return;
    ++state.count.open_signals;
    open=true;
}

void tally(Pressure& live,const Bank bank,const bool add) {
    Count& slot=bank==Bank::integer?live.integer:bank==Bank::vector?live.vector:live.unresolved;
    if (add) ++slot;
    else if (slot) --slot;
}

void RegisterStream::survey(const Dag& dag) {
    turns.clear();
    live.clear();
    const llvm::LiveIntervals* intervals=dag.getLIS();
    if (!intervals) return;
    const File banks=classes(dag);
    for (Count id=0U;id<dag.MRI.getNumVirtRegs();++id) {
        const llvm::Register reg=llvm::Register::index2VirtReg(id);
        if (dag.MRI.reg_nodbg_empty(reg) || !(*intervals).hasInterval(reg)) continue;
        const Bank bank=identify(dag,banks,reg);
        for (const llvm::LiveRange::Segment& part : (*intervals).getInterval(reg)) {
            turns.push_back(Turn{part.start,bank,true});
            turns.push_back(Turn{part.end,bank,false});
        }
    }
    // Turns at one place are summed before anyone looks, so their order
    // among themselves does not matter.
    std::stable_sort(turns.begin(),turns.end(),Earlier{});
    live.reserve(turns.size());
    Count integer=0U;
    Count vector=0U;
    Count unknown=0U;
    for (const Turn& turn : turns) {
        Count& slot=turn.bank==Bank::integer?integer:turn.bank==Bank::vector?vector:unknown;
        // An end may be listed before a start at the same place. The sum
        // over the place is right, so let it wrap in between.
        slot+=turn.starts?1U:std::numeric_limits<Count>::max();
        live.push_back(Pressure{integer,vector,unknown});
    }
}

Pressure RegisterStream::at_start(const Dag& dag) const {
    const llvm::LiveIntervals* intervals=dag.getLIS();
    if (!intervals || turns.empty()) return Pressure{};
    const MachineInstr& first=*dag.SUnits.front().getInstr();
    const Turn here{(*intervals).getInstructionIndex(first).getBaseIndex(),Bank::none,false};
    const std::vector<Turn>::const_iterator after=std::upper_bound(turns.begin(),turns.end(),here,Earlier{});
    if (after==turns.begin()) return Pressure{};
    return live[static_cast<std::size_t>(after-turns.begin())-1U];
}

Pressure RegisterStream::passing(const Dag& dag,const File& banks) {
    Pressure through=at_start(dag);
    for (const SUnit& unit : dag.SUnits) {
        const MachineInstr& mi=*unit.getInstr();
        for (const llvm::MachineOperand& op : mi.operands()) {
            if (!op.isReg() || !op.readsReg() || !op.getReg().isVirtual()) continue;
            Local& slot=slots[op.getReg().virtRegIndex()];
            if (slot.reg) continue;
            slot.reg=op.getReg();
            touched.push_back(op.getReg().virtRegIndex());
            tally(through,identify(dag,banks,op.getReg()),false);
        }
        for (const llvm::MachineOperand& op : mi.operands()) {
            if (!op.isReg() || !op.isDef() || !op.getReg().isVirtual()) continue;
            Local& slot=slots[op.getReg().virtRegIndex()];
            if (slot.reg) continue;
            slot.reg=op.getReg();
            touched.push_back(op.getReg().virtRegIndex());
        }
    }
    for (const Count id : touched) slots[id]=Local{};
    touched.clear();
    return through;
}

void RegisterStream::enter(const Dag& dag) {
    const llvm::MachineBasicBlock& here=*(*dag.SUnits.front().getInstr()).getParent();
    open=false;
    if (owed.size()<dag.MRI.getNumVirtRegs()) owed.resize(dag.MRI.getNumVirtRegs());
    const Place now{dag.MF.getName().str(),dag.MF.getFunctionNumber(),here.getNumber()};
    const bool same=now.function==place.function && now.name==place.name;
    if (same && now.block==place.block) return;
    if (!same || place.block<0) survey(dag);
    place=now;
    beyond=downstream(dag.MF.getFunction(),&here);
    for (const Count id : marked) owed[id]=Owed{};
    marked.clear();
}

void RegisterStream::charge(const Count id,const Site producer,const bool leaves) {
    Demand total{};
    const bool later=owed[id].set;
    if (later) total=owed[id].demand;
    if (leaves && beyond.known) total=later_of(total,beyond.leaving);
    if (later || (leaves && beyond.known)) demand(producer,total);
}

// Backward, as liveness is found: a definition ends the demand on its
// name, and a read adds everything that waits for the reader.
void RegisterStream::settle(const Dag& dag,const bool priced) {
    for (std::size_t k=dag.SUnits.size();k!=0U;--k) {
        const SUnit& unit=dag.SUnits[k-1U];
        const MachineInstr& mi=*unit.getInstr();
        for (const llvm::MachineOperand& op : mi.operands()) {
            if (op.isReg() && op.isDef() && op.getReg().isVirtual()) owed[op.getReg().virtRegIndex()].set=false;
        }
        Demand waits{1U,std::nullopt};
        if (priced) {
            const Dates tail=state.planner.tail(Site{unit.NodeNum});
            waits=Demand{tail.minimum,open?std::nullopt:std::optional<Tick>(tail.padded)};
        }
        for (const llvm::MachineOperand& op : mi.operands()) {
            if (!op.isReg() || !op.readsReg() || !op.getReg().isVirtual()) continue;
            const Count id=op.getReg().virtRegIndex();
            Owed& slot=owed[id];
            slot.demand=slot.set?later_of(slot.demand,waits):waits;
            if (!slot.set) marked.push_back(id);
            slot.set=true;
        }
    }
}

// Arguments of the call that ends the region wait for nothing here, but the
// call's own work waits for them.
void describe_call(const Dag& dag) {
    const MachineInstr* end=dag.ExitSU.getInstr();
    const Downstream& beyond=state.registers.beyond;
    if (!end || !(*end).isCall() || !beyond.known) return;
    for (const SDep& edge : dag.ExitSU.Preds) {
        if (!edge.isAssignedRegDep() || !member(dag,edge.getSUnit())) continue;
        state.registers.demand(Site{(*edge.getSUnit()).NodeNum},beyond.calls);
    }
}

// Numbers the lines that accesses are known to share, in the order they
// come. The object is an IR value or one of LLVM's own stack and constant
// places. Its alignment is not looked up, so this is nearness only.
void describe_lines(const Dag& dag) {
    constexpr unsigned line_bits=6U;
    state.lines.clear();
    for (const SUnit& su : dag.SUnits) {
        const MachineInstr& mi=*su.getInstr();
        if (!mi.hasOneMemOperand()) continue;
        const llvm::MachineMemOperand& memory=**mi.memoperands_begin();
        std::int64_t offset=memory.getOffset();
        const void* object=memory.getPseudoValue();
        if (const llvm::Value* pointer=memory.getValue()) {
            std::int64_t inner=0;
            object=llvm::GetPointerBaseWithConstantOffset(pointer,inner,dag.MF.getDataLayout());
            offset+=inner;
        }
        if (!object) continue;
        const std::pair<const void*,std::int64_t> key(object,offset>>line_bits);
        const Count number=(*state.lines.try_emplace(key,static_cast<Count>(state.lines.size())).first).second;
        state.planner.line(Site{su.NodeNum},number);
    }
}

// Accesses that the load and store optimizer could pair but LLVM did not
// cluster, because some other access lies between them in its graph. Its
// own test decides which pairs qualify. Each site is linked once at most,
// and LLVM's clusters were linked first.
void describe_pairs(const Dag& dag,std::vector<Access>& found) {
    found.clear();
    llvm::SmallVector<const llvm::MachineOperand*,4> bases{};
    for (const SUnit& su : dag.SUnits) {
        const MachineInstr& mi=*su.getInstr();
        if (mi.mayLoad()==mi.mayStore()) continue;
        bases.clear();
        std::int64_t offset=0;
        bool scalable=false;
        llvm::LocationSize width=llvm::LocationSize::precise(0);
        if (!(*dag.TII).getMemOperandsWithOffsetWidth(mi,bases,offset,scalable,width,dag.TRI)) continue;
        if (bases.size()!=1U || scalable || !width.hasValue() || width.isScalable()) continue;
        const llvm::MachineOperand& base=*bases.front();
        if (!base.isReg() && !base.isFI()) continue;
        const unsigned id=base.isReg()?base.getReg().id():static_cast<unsigned>(base.getIndex());
        found.push_back(Access{&base,offset,width.getValue().getFixedValue(),su.NodeNum,mi.mayStore(),
                               base.isFI(),id});
    }
    std::sort(found.begin(),found.end(),ByPlace{});
    for (std::size_t k=1U;k<found.size();++k) {
        const Access& a=found[k-1U];
        const Access& b=found[k];
        if (a.store!=b.store || a.frame!=b.frame || a.id!=b.id) continue;
        const std::uint64_t bytes=a.bytes+b.bytes;
        if (bytes>64U) continue;
        const llvm::MachineOperand* first[1]={a.base};
        const llvm::MachineOperand* second[1]={b.base};
        if (!(*dag.TII).shouldClusterMemOps(first,a.offset,false,second,b.offset,false,2U,
                                            static_cast<unsigned>(bytes))) continue;
        const Count early=std::min(a.site,b.site);
        const Count late=std::max(a.site,b.site);
        if (state.planner.bunching()) state.planner.offer(Site{early},Site{late},stx_gate::Car::pair,true);
        else state.count.links+=static_cast<Count>(state.planner.link(Site{early},Site{late},true));
    }
}

[[nodiscard]] bool reads_or_writes(const MachineInstr& mi,const llvm::Register reg,const llvm::TargetRegisterInfo& info) {
    for (const llvm::MachineOperand& op : mi.operands()) {
        if (op.isRegMask() && op.clobbersPhysReg(reg.asMCReg())) return true;
        if (op.isReg() && op.getReg().isPhysical() && info.regsOverlap(op.getReg(),reg)) return true;
    }
    return false;
}

[[nodiscard]] bool compare_of(const Dag& dag,const MachineInstr& cmp,const MachineInstr& sub) {
    const llvm::StringRef a=(*dag.TII).getName(cmp.getOpcode());
    const llvm::StringRef b=(*dag.TII).getName(sub.getOpcode());
    const bool registers=(a=="SUBSXrr" && b=="SUBXrr") || (a=="SUBSWrr" && b=="SUBWrr");
    const bool immediates=(a=="SUBSXri" && b=="SUBXri") || (a=="SUBSWri" && b=="SUBWri");
    if (!registers && !immediates) return false;
    const llvm::MachineOperand& def=cmp.getOperand(0U);
    if (!def.isDead() && !(def.getReg().isPhysical() && dag.MRI.isReserved(def.getReg()))) return false;
    if (cmp.getNumOperands()<3U || sub.getNumOperands()<3U) return false;
    for (unsigned k=1U;k<3U;++k) {
        const llvm::MachineOperand& x=cmp.getOperand(k);
        const llvm::MachineOperand& y=sub.getOperand(k);
        if (x.isReg()!=y.isReg()) return false;
        if (x.isReg() && x.getReg()!=y.getReg()) return false;
        if (x.isImm() && (!y.isImm() || x.getImm()!=y.getImm())) return false;
    }
    if (immediates && cmp.getNumOperands()>3U && sub.getNumOperands()>3U && cmp.getOperand(3U).isImm() &&
        sub.getOperand(3U).isImm() && cmp.getOperand(3U).getImm()!=sub.getOperand(3U).getImm())
        return false;
    return true;
}

// The rest of the buncher's offers: a copy from a physical register beside
// the call that wrote it, a copy into one beside the call that reads it,
// and a SUB beside the CMP of the same operands. No later pass merges such
// a SUB and CMP into one SUBS, so that car is adjacency only.
void describe_cars(const Dag& dag) {
    for (const SUnit& su : dag.SUnits) {
        const MachineInstr& mi=*su.getInstr();
        if (!mi.isCopy()) continue;
        const llvm::Register into=mi.getOperand(0U).getReg();
        const llvm::Register from=mi.getOperand(1U).getReg();
        if (from.isPhysical() && into.isVirtual() && !dag.MRI.isReserved(from)) {
            const SUnit* call=nullptr;
            for (const SDep& e : su.Preds) {
                const SUnit* other=e.getSUnit();
                if (e.isWeak() || !member(dag,other) || !(*(*other).getInstr()).isCall()) continue;
                if (!reads_or_writes(*(*other).getInstr(),from,*dag.TRI)) continue;
                if (!call || (*other).NodeNum>(*call).NodeNum) call=other;
            }
            if (call) state.planner.offer(Site{(*call).NodeNum},Site{su.NodeNum},stx_gate::Car::copy,true);
        }
        if (into.isPhysical() && from.isVirtual() && !dag.MRI.isReserved(into)) {
            const SUnit* call=nullptr;
            for (const SDep& e : su.Succs) {
                const SUnit* other=e.getSUnit();
                if (e.isWeak() || !member(dag,other) || !(*(*other).getInstr()).isCall()) continue;
                if (!reads_or_writes(*(*other).getInstr(),into,*dag.TRI)) continue;
                if (!call || (*other).NodeNum<(*call).NodeNum) call=other;
            }
            if (call) state.planner.offer(Site{su.NodeNum},Site{(*call).NodeNum},stx_gate::Car::copy,false);
        }
    }
    for (const SUnit& a : dag.SUnits) {
        for (const SUnit& b : dag.SUnits) {
            if (&a==&b || !compare_of(dag,*a.getInstr(),*b.getInstr())) continue;
            const Count early=std::min(a.NodeNum,b.NodeNum);
            const Count late=std::max(a.NodeNum,b.NodeNum);
            state.planner.offer(Site{early},Site{late},stx_gate::Car::subs,false);
        }
    }
}

// Every strong edge inside the region binds the plan. LLVM's weak edges
// are its own preferences and are left out.
[[nodiscard]] Input describe(const Dag& dag,const Architecture arch,const bool pairs) {
    const Count n=static_cast<Count>(dag.SUnits.size());
    if (dag.MRI.getNumVirtRegs()>maximum_sites) return Input::size;
    Tick operands=0U;
    for (const SUnit& su : dag.SUnits) {
        if (!member(dag,&su) || !su.getInstr()) return Input::order;
        operands+=(*su.getInstr()).getNumOperands();
    }
    if (operands>maximum_operands/2U) return Input::size;
    state.planner.begin(arch,n,static_cast<Count>(2U*operands));
    for (const SUnit& su : dag.SUnits) {
        const Site site{su.NodeNum};
        Service& cost=state.planner.service(site);
        const Input status=service(dag,*su.getInstr(),cost);
        if (status!=Input::priced) return status;
        state.count.memory+=static_cast<Count>(cost.lane==Lane::memory);
        for (const SDep& e : su.Succs) {
            // LLVM clusters accesses that its load and store optimizer can
            // pair. On Arm64 a cluster is one such pair, which then is one
            // instruction. The order of the edge is the order of the pair.
            const SUnit* other=e.getSUnit();
            if (e.isCluster() && other!=&dag.ExitSU && member(dag,other)) {
                if (state.planner.bunching()) {
                    // Accesses pair; anything else LLVM clusters is macro-fusion,
                    // which is adjacency and never free.
                    const bool memory=(*su.getInstr()).mayLoadOrStore() && (*(*other).getInstr()).mayLoadOrStore();
                    state.planner.offer(site,Site{(*other).NodeNum},memory?stx_gate::Car::pair:stx_gate::Car::fusion,
                                        memory && pairs);
                } else {
                    state.count.links+=static_cast<Count>(state.planner.link(site,Site{(*other).NodeNum},pairs));
                }
            }
            if (e.isNormalMemory() && !e.isMustAlias()) {
                // Keep the alias edge intact. An exposed write gets the
                // same one-tick hint as an uncertain single-line read.
                cost.padding=std::max(cost.padding,1U);
                ++state.count.alias;
            }
            const SUnit* dest=e.getSUnit();
            if (e.isWeak() && !e.isCluster() && dest!=&dag.ExitSU && member(dag,dest)) {
                state.planner.weak(site,Site{(*dest).NodeNum});
                // The copy zipper: the copy beside what its weak edge names.
                const bool later=(*(*dest).getInstr()).isCopy();
                if (state.planner.bunching() && (later || (*su.getInstr()).isCopy()))
                    state.planner.offer(site,Site{(*dest).NodeNum},stx_gate::Car::copy,later);
            }
            if (e.isWeak() || dest==&dag.ExitSU) continue;
            if (!member(dag,dest) || !state.planner.require(site,Site{(*dest).NodeNum},carries_time(e)))
                return Input::order;
        }
    }
    describe_exit(dag);
    describe_call(dag);
    describe_lines(dag);
    if (pairs) describe_pairs(dag,state.accesses);
    if (state.planner.bunching()) describe_cars(dag);
    state.registers.prepare(dag,state.planner,static_cast<Count>(operands));
    return Input::priced;
}

// Study log only. LLVM's preferences beside the edges that bind: the weak
// edges its copy constraint adds so that a copy's two sides need not
// overlap, and its bias that keeps a copy from a physical register at the
// top of a region and a copy into one at the bottom.
enum class Copy { other, from_physical, to_physical };
[[nodiscard]] Copy copy_kind(const MachineInstr& mi) {
    if (!mi.isCopy()) return Copy::other;
    if (mi.getOperand(0U).getReg().isPhysical()) return Copy::to_physical;
    if (mi.getOperand(1U).getReg().isPhysical()) return Copy::from_physical;
    return Copy::other;
}

struct Kept {
    Count weak{};
    Count broken{};
    // Instructions other than such copies that come before a copy from a
    // physical register, or after a copy into one, summed over the copies.
    Count late{};
    Count early{};
};

// order[j] is the site at position j, at[s] the position of site s.
[[nodiscard]] Kept keeping(const Dag& dag,const std::vector<Count>& order,const std::vector<Count>& at) {
    Kept out{};
    for (const SUnit& su : dag.SUnits) {
        for (const SDep& e : su.Preds) {
            if (!e.isWeak() || e.isCluster() || !member(dag,e.getSUnit())) continue;
            ++out.weak;
            out.broken+=static_cast<Count>(at[(*e.getSUnit()).NodeNum]>at[su.NodeNum]);
        }
    }
    Count before=0U;
    for (const Count site : order) {
        const Copy kind=copy_kind(*dag.SUnits[site].getInstr());
        if (kind==Copy::from_physical) out.late+=before;
        else ++before;
    }
    Count after=0U;
    for (std::size_t j=order.size();j!=0U;--j) {
        const Copy kind=copy_kind(*dag.SUnits[order[j-1U]].getInstr());
        if (kind==Copy::to_physical) out.early+=after;
        else ++after;
    }
    return out;
}

void describe_weak(const Dag& dag,const std::span<const Position> table) {
    const Count n=static_cast<Count>(dag.SUnits.size());
    std::vector<Count> incoming(n);
    std::vector<Count> order(n);
    std::vector<Count> at(n);
    for (Count k=0U;k<n;++k) {
        incoming[k]=k;
        order[k]=table[k].site;
        at[k]=table[k].ordinal;
    }
    const Kept before=keeping(dag,incoming,incoming);
    const Kept now=keeping(dag,order,at);
    const MachineInstr& first=*dag.SUnits.front().getInstr();
    std::string text{};
    llvm::raw_string_ostream line(text);
    line<<"WEAK "<<dag.MF.getName()<<' '<<(*first.getParent()).getNumber()<<' '<<n
        <<' '<<static_cast<unsigned>(state.decision.verdict)<<' '<<static_cast<unsigned>(state.follows)
        <<' '<<now.weak<<' '<<before.broken<<' '<<now.broken<<' '<<before.late<<' '<<now.late
        <<' '<<before.early<<' '<<now.early<<'\n';
    for (const SUnit& su : dag.SUnits) {
        for (const SDep& e : su.Preds) {
            if (!e.isWeak() || e.isCluster() || !member(dag,e.getSUnit())) continue;
            if (at[(*e.getSUnit()).NodeNum]<at[su.NodeNum]) continue;
            line<<"  BROKE "<<at[(*e.getSUnit()).NodeNum]<<' ';
            (*(*e.getSUnit()).getInstr()).print(line,false,false,true,false,dag.TII);
            line<<" || "<<at[su.NodeNum]<<' ';
            (*su.getInstr()).print(line,false,false,true,false,dag.TII);
            line<<'\n';
        }
    }
    line.flush();
    llvm::errs()<<text;
}

// What an order costs the register allocator in moves (rule 13). A weak
// edge of LLVM's copy constraint that the order breaks leaves the copy's
// two sides overlapping with different values: one move. A copy between a
// virtual and a physical register costs one move where the virtual value
// is live while the physical register holds something else, or holds the
// copy while the virtual value is still read: the two cannot share the
// register. The physical register's live ranges are read from the
// region's own operands, calls clobbering what they do not preserve, and
// the instruction that ends the region.
struct Physical {
    Count site{};
    llvm::Register value{};
    llvm::MCRegister reg{};
    bool from{};
};

// Positions along an order: -1 is before the region, n its end.
struct Span {
    std::int64_t first{};
    std::int64_t last{};
};

[[nodiscard]] Count broken_weak(const Dag& dag,const std::vector<Count>& at) {
    Count broken=0U;
    for (const SUnit& su : dag.SUnits) {
        for (const SDep& e : su.Preds) {
            if (!e.isWeak() || e.isCluster() || !member(dag,e.getSUnit())) continue;
            broken+=static_cast<Count>(at[(*e.getSUnit()).NodeNum]>at[su.NodeNum]);
        }
    }
    return broken;
}

void physical_copies(const Dag& dag,std::vector<Physical>& out) {
    out.clear();
    for (const SUnit& su : dag.SUnits) {
        const MachineInstr& mi=*su.getInstr();
        if (!mi.isCopy()) continue;
        const llvm::Register into=mi.getOperand(0U).getReg();
        const llvm::Register from=mi.getOperand(1U).getReg();
        Physical copy{};
        copy.site=su.NodeNum;
        if (into.isPhysical() && from.isVirtual()) {
            copy.reg=into.asMCReg();
            copy.value=from;
        } else if (from.isPhysical() && into.isVirtual()) {
            copy.reg=from.asMCReg();
            copy.value=into;
            copy.from=true;
        } else {
            continue;
        }
        if (dag.MRI.isReserved(copy.reg)) continue;
        out.push_back(copy);
    }
}

[[nodiscard]] bool reads_physical(const Dag& dag,const MachineInstr& mi,const llvm::MCRegister reg) {
    for (const llvm::MachineOperand& op : mi.operands()) {
        if (op.isReg() && op.readsReg() && op.getReg().isPhysical() && (*dag.TRI).regsOverlap(op.getReg(),reg))
            return true;
    }
    return false;
}

[[nodiscard]] bool writes_physical(const Dag& dag,const MachineInstr& mi,const llvm::MCRegister reg) {
    for (const llvm::MachineOperand& op : mi.operands()) {
        if (op.isRegMask() && op.clobbersPhysReg(reg)) return true;
        if (op.isReg() && op.isDef() && op.getReg().isPhysical() && (*dag.TRI).regsOverlap(op.getReg(),reg))
            return true;
    }
    return false;
}

// Where the physical register is live along the order: from a write, or
// from before the region, to its last read before the next write. A write
// nothing reads, such as a call's clobber, is live at that place alone.
void physical_spans(const Dag& dag,const std::vector<Count>& order,const llvm::MCRegister reg,std::vector<Span>& out) {
    out.clear();
    const std::int64_t n=static_cast<std::int64_t>(order.size());
    std::int64_t start=-1;
    std::int64_t read=-2;
    for (std::int64_t k=0;k<n;++k) {
        const MachineInstr& mi=*dag.SUnits[order[static_cast<std::size_t>(k)]].getInstr();
        if (reads_physical(dag,mi,reg)) read=k;
        if (!writes_physical(dag,mi,reg)) continue;
        if (read!=-2) out.push_back(Span{start,read});
        start=k;
        read=k;
    }
    const llvm::MachineBasicBlock& block=*(*dag.SUnits.front().getInstr()).getParent();
    if (dag.end()!=block.end() && reads_physical(dag,*dag.end(),reg)) read=n;
    if (read!=-2) out.push_back(Span{start,read});
}

// From the value's first definition in the region, or from before it, to
// its last read, or to the end if it leaves the region.
[[nodiscard]] Span value_span(const Dag& dag,const std::vector<Count>& at,const llvm::Register value) {
    const std::int64_t n=static_cast<std::int64_t>(at.size());
    std::int64_t def=n;
    std::int64_t first_read=n;
    std::int64_t last_read=-1;
    for (const SUnit& su : dag.SUnits) {
        const std::int64_t k=static_cast<std::int64_t>(at[su.NodeNum]);
        for (const llvm::MachineOperand& op : (*su.getInstr()).operands()) {
            if (!op.isReg() || op.getReg()!=value) continue;
            if (op.isDef()) def=std::min(def,k);
            if (op.readsReg()) {
                first_read=std::min(first_read,k);
                last_read=std::max(last_read,k);
            }
        }
    }
    Span span{def,last_read};
    if (first_read<=def) span.first=-1;
    const llvm::LiveIntervals* intervals=dag.getLIS();
    if (intervals && (*intervals).hasInterval(value)) {
        const MachineInstr& last=*dag.SUnits.back().getInstr();
        const llvm::SlotIndex exit=(*intervals).getInstructionIndex(last).getDeadSlot();
        if ((*intervals).getInterval(value).liveAt(exit)) span.last=n;
    } else {
        span.last=n;
    }
    if (span.last<span.first) span.last=span.first;
    return span;
}

[[nodiscard]] Count overlaps(const Dag& dag,const std::vector<Physical>& copies,const std::vector<Count>& order,
                             const std::vector<Count>& at,std::vector<Span>& spans) {
    Count moves=0U;
    for (const Physical& copy : copies) {
        const Span value=value_span(dag,at,copy.value);
        physical_spans(dag,order,copy.reg,spans);
        bool apart=true;
        for (const Span& held : spans) {
            if (held.first<value.last && value.first<held.last) apart=false;
        }
        moves+=static_cast<Count>(!apart);
    }
    return moves;
}

// The incoming order with LLVM's bias for physical copies: each copy from
// a physical register as early as its edges allow, each copy into one as
// late. What LLVM's own order would leave the allocator, as far as these
// copies go. LLVM keeps its weak edges, so none is broken there.
void biased(const Dag& dag,const std::vector<Physical>& copies,std::vector<Count>& order) {
    const Count n=static_cast<Count>(dag.SUnits.size());
    order.resize(n);
    for (Count k=0U;k<n;++k) order[k]=k;
    for (const Physical& copy : copies) {
        const std::vector<Count>::iterator here=std::find(order.begin(),order.end(),copy.site);
        order.erase(here);
        const SUnit& su=dag.SUnits[copy.site];
        std::size_t place=copy.from?0U:order.size();
        if (copy.from) {
            for (std::size_t k=0U;k<order.size();++k) {
                for (const SDep& e : su.Preds) {
                    if (!e.isWeak() && member(dag,e.getSUnit()) && (*e.getSUnit()).NodeNum==order[k]) place=k+1U;
                }
            }
        } else {
            for (std::size_t k=order.size();k!=0U;--k) {
                for (const SDep& e : su.Succs) {
                    if (!e.isWeak() && member(dag,e.getSUnit()) && (*e.getSUnit()).NodeNum==order[k-1U]) place=k-1U;
                }
            }
        }
        order.insert(order.begin()+static_cast<std::ptrdiff_t>(place),copy.site);
    }
}

struct Moves {
    unsigned long long regions{};
    unsigned long long refused{};
    unsigned long long planned{};
    unsigned long long reference{};
};
thread_local Moves moves_tally{};

// A winning plan may not cost the allocator more moves than LLVM's order
// would. Each move is an instruction, and an order that runs more
// instructions is refused whatever it gains.
[[nodiscard]] bool costs_moves(const Dag& dag) {
    std::vector<Physical> copies{};
    physical_copies(dag,copies);
    const Count n=static_cast<Count>(dag.SUnits.size());
    std::vector<Span> spans{};
    const Count planned=broken_weak(dag,state.rank)+overlaps(dag,copies,state.route,state.rank,spans);
    std::vector<Count> reference{};
    biased(dag,copies,reference);
    std::vector<Count> at(n);
    for (Count k=0U;k<n;++k) at[reference[k]]=k;
    const Count expected=overlaps(dag,copies,reference,at,spans);
    ++moves_tally.regions;
    moves_tally.planned+=planned;
    moves_tally.reference+=expected;
    const bool refused=planned>expected;
    moves_tally.refused+=static_cast<unsigned long long>(refused);
    return refused;
}

// A region without a price, or whose plan does not beat its incoming
// order, is LLVM's to order (keep-incoming keeps the incoming order). The
// route is then the incoming order, for the price and the study logs.
void choose_route(const Count n) {
    state.decision=stx_gate::Decision{};
    state.route.resize(n);
    if (state.input==Input::priced) {
        state.decision=state.planner.settle();
        std::copy(state.planner.route().begin(),state.planner.route().end(),state.route.begin());
    } else {
        for (Count k=0U;k<n;++k) state.route[k]=k;
    }
    state.rank.resize(n);
    for (Count k=0U;k<n;++k) state.rank[state.route[k]]=k;
    state.picked.clear();
    state.next=0U;
    state.abandoned=false;
}

void abandon_plan() {
    state.abandoned=true;
    for (Count k=0U;k<state.route.size();++k) {
        state.route[k]=k;
        state.rank[k]=k;
    }
    state.next=0U;
}

[[nodiscard]] SUnit& upcoming(Dag& dag) {
    while (state.next<state.route.size() && dag.SUnits[state.route[state.next]].isScheduled) ++state.next;
    if (state.next==state.route.size()) llvm::report_fatal_error("ready queue outlived its region");
    return dag.SUnits[state.route[state.next]];
}

// LLVM withholds a released instruction while its own cycle model sees a
// hazard. That is a delay, and the route already accounts for delay. Let
// LLVM's clock run until the hazard is gone, as it does itself when nothing
// is available. The bound only guards against a hazard that never clears.
[[nodiscard]] bool await(llvm::SchedBoundary& top,SUnit& wanted) {
    constexpr Count patience=1024U;
    for (Count k=0U;k<patience;++k) {
        if (top.Available.isInQueue(&wanted)) return true;
        if (!top.Pending.isInQueue(&wanted)) return false;
        // A full available queue also holds back instructions. One that is
        // ready and free of hazards may be taken from the pending queue.
        if (wanted.TopReadyCycle<=top.getCurrCycle() && !top.checkHazard(&wanted)) return true;
        top.bumpCycle(top.getCurrCycle()+1U);
        top.releasePending();
    }
    return false;
}

[[nodiscard]] SUnit* select(Dag& dag,llvm::SchedBoundary& top) {
    SUnit* best=&upcoming(dag);
    bool released=await(top,*best);
    if (!released && !state.abandoned && state.decision.verdict==stx_gate::Verdict::improved) {
        abandon_plan();
        best=&upcoming(dag);
        released=await(top,*best);
    }
    if (!released) {
        ++state.count.strays;
        best=*top.Available.begin();
        for (SUnit* su : top.Available) {
            if (state.rank[(*su).NodeNum]<state.rank[(*best).NodeNum]) best=su;
        }
    }
    if (top.Available.size()<2U) return best;
    ++state.count.choices;
    Count first=(*best).NodeNum;
    for (const SUnit* su : top.Available) first=std::min(first,(*su).NodeNum);
    state.count.changed_first+=static_cast<Count>(first!=(*best).NodeNum);
    return best;
}
// Study output (STX_SLIDE_PROFILE set): the slide's line for each region,
// a SLIDE line with its spending and price, then each place as live
// values, values beyond the budget, the uncovered wait, the score and the
// attempts made around it.
void describe_slide(const Dag& dag) {
    const char* raw=std::getenv("STX_SLIDE_PROFILE");
    if (!raw || !*raw) return;
    const stx_gate::SlideReport& r=state.planner.slide_report();
    std::string text{};
    llvm::raw_string_ostream line(text);
    line<<"SLIDE "<<dag.MF.getName()<<' '<<(*(*dag.SUnits.front().getInstr()).getParent()).getNumber()<<' '
        <<dag.SUnits.size()<<' '<<r.budget<<' '<<r.attempts<<' '<<r.accepted<<' '<<r.hot<<' '<<r.cold<<' '
        <<r.start<<' '<<r.finish<<' '<<static_cast<unsigned>(state.decision.verdict)<<" |";
    if (state.planner.bunching()) {
        const stx_gate::BunchReport& b=state.planner.bunch_report();
        line<<" bunch";
        for (std::size_t k=0U;k<4U;++k)
            line<<' '<<b.offered[k]<<','<<b.bound[k]<<','<<b.refused_taken[k]<<','<<b.refused_size[k]<<','
                <<b.refused_order[k]<<','<<b.refused_cycle[k];
        line<<' '<<b.cars<<' '<<b.members<<' '<<b.vanishing<<" |";
    }
    for (const stx_gate::Point& point : state.planner.profile())
        line<<' '<<point.live<<','<<point.over<<','<<point.wait<<','<<point.score<<','<<point.tries;
    line<<'\n';
    line.flush();
    llvm::errs()<<text;
}
} // namespace

Region::Region(Dag& dag) : owner_(dag) {
    if (state.mode==Mode::off || state.owner || dag.SUnits.empty()) return;
    if (dag.SUnits.size()>maximum_sites) return;
    const llvm::Triple& target=dag.MF.getTarget().getTargetTriple();
    if (!target.isAArch64() && target.getArch()!=llvm::Triple::x86_64) return;
    const Architecture arch=stx_gate::pricing(target.isAArch64()?Architecture::arm64:Architecture::x86_64);
    // An allocation failure ends the compilation. Falling back to another
    // order would let the state of the host choose the output.
    state.count=Totals{};
    const Count n=static_cast<Count>(dag.SUnits.size());
    if (state.log && state.positions.size()<n) state.positions.resize(n);
    state.registers.enter(dag);
    state.input=describe(dag,arch,target.isAArch64());
    if (state.input==Input::priced) {
        std::vector<Physical> copies{};
        physical_copies(dag,copies);
        for (const Physical& copy : copies) state.planner.end(Site{copy.site},copy.from);
    }
    choose_route(n);
    if (state.input==Input::priced && !stx_gate::study().astra) describe_slide(dag);
    if (state.decision.verdict==stx_gate::Verdict::improved && !stx_gate::study().moves_free && costs_moves(dag)) {
        state.decision.verdict=stx_gate::Verdict::rejected;
        state.decision.proposed=state.decision.before;
        for (Count k=0U;k<n;++k) {
            state.route[k]=k;
            state.rank[k]=k;
        }
    }
    state.registers.settle(dag,state.input==Input::priced);
    const bool won=state.decision.verdict==stx_gate::Verdict::improved;
    state.follows=state.guide && (won || !state.keeps_llvm);
    state.owner=&owner_;
    active_=true;
}

Region::~Region() {
    if (!active_) return;
    state.owner=nullptr;
}

bool raised(const MachineInstr& instruction) noexcept {
    const llvm::MDNode* mark=instruction.getPCSections();
    if (!mark || (*mark).getNumOperands()!=1U) return false;
    const llvm::MDString* name=llvm::dyn_cast_or_null<llvm::MDString>((*mark).getOperand(0U).get());
    return name && (*name).getString()==raised_mark;
}

void release(llvm::MachineFunction& function) {
    for (llvm::MachineBasicBlock& block : function) {
        for (MachineInstr& instruction : block.instrs()) {
            if (raised(instruction)) instruction.setPCSections(function,nullptr);
        }
    }
}

void moves_line(llvm::raw_ostream& out) {
    out<<"STX-MOVES regions "<<moves_tally.regions<<" refused "<<moves_tally.refused<<" planned "
       <<moves_tally.planned<<" reference "<<moves_tally.reference<<'\n';
    moves_tally=Moves{};
}

bool suppliesPressure(const llvm::MachineFunction& function) noexcept {
    const llvm::Triple& target=function.getTarget().getTargetTriple();
    const bool supported=target.isAArch64() || target.getArch()==llvm::Triple::x86_64;
    return state.guide && supported && !state.keeps_llvm;
}

bool owns(const Dag& dag) noexcept {
    const bool enabled=state.follows && state.owner==&dag;
    return enabled;
}

void generic(const Dag& dag) {
    if (state.owner!=&dag) return;
    if (state.follows) llvm::report_fatal_error("LLVM candidate ranking entered a Priroda region");
    ++state.count.generic;
}

SUnit* pick(Dag& dag,llvm::SchedBoundary& top) {
    if (top.Available.empty()) llvm::report_fatal_error("empty LLVM ready queue");
    SUnit* selected=select(dag,top);
    if (state.log && (!member(dag,selected) || !(*selected).isTopReady() || (*selected).isScheduled ||
                      (!top.Available.isInQueue(selected) && !top.Pending.isInQueue(selected))))
        llvm::report_fatal_error("unavailable instruction");
    ++state.count.picks;
    state.picked.push_back((*selected).NodeNum);
    return selected;
}

void Region::finish() {
    if (!active_) return;
    const bool priced=state.input==Input::priced;
    if (state.guide) {
        const bool won=state.decision.verdict==stx_gate::Verdict::improved;
        const bool complete=state.picked.size()==owner_.SUnits.size();
        Outcome outcome{state.decision,won?state.decision.proposed:state.decision.before,
                        static_cast<unsigned>(owner_.SUnits.size()),state.count.picks,state.count.choices,
                        state.count.changed_first,state.count.signals,state.count.open_signals,
                        state.count.strays,priced,state.abandoned,false};
        if (priced && (state.count.strays || state.abandoned) && complete) {
            outcome.final=state.planner.price(state.picked);
            const bool arm=owner_.MF.getTarget().getTargetTriple().isAArch64();
            const Budget limits=budget(stx_gate::pricing(arm?Architecture::arm64:Architecture::x86_64));
            outcome.broke_rule=stx_gate::judge(state.decision.before,outcome.final,limits,true,true)==
                               stx_gate::Verdict::rejected;
        }
        report(outcome);
    }
    if (!state.log) return;
    // The physical-copy fixup may move an instruction after selection.
    // Inspect the resulting preallocation listing, including those moves.
    const Count n=static_cast<Count>(owner_.SUnits.size());
    const std::span<Position> table=std::span<Position>(state.positions).first(n);
    std::fill(table.begin(),table.end(),Position{n,0U});
    Count k=0U;
    for (llvm::MachineBasicBlock::iterator it=owner_.begin();it!=owner_.end();++it) {
        SUnit* su=owner_.getSUnit(&*it);
        if (!su) continue;
        if (!member(owner_,su) || k>=n || table[(*su).NodeNum].ordinal!=n)
            llvm::report_fatal_error("unexpected preallocation instruction");
        table[k].site=(*su).NodeNum;
        table[(*su).NodeNum].ordinal=k;
        ++k;
    }
    if (k!=n || (state.follows && n!=state.count.picks))
        llvm::report_fatal_error("incomplete preallocation order");
    Count hard=0U;
    for (const SUnit& su : owner_.SUnits) {
        for (const SDep& e : su.Preds) {
            if (e.isWeak() || e.getSUnit()==&owner_.EntrySU) continue;
            const SUnit* src=e.getSUnit();
            if (!member(owner_,src) || table[(*src).NodeNum].ordinal>=table[su.NodeNum].ordinal)
                llvm::report_fatal_error("preallocation dependency lost");
            ++hard;
        }
    }
    describe_weak(owner_,table);
    // Price the listing as it stands, whoever chose it.
    for (Count j=0U;j<n;++j) state.rank[j]=table[j].site;
    const stx_gate::Price actual=priced?state.planner.price(state.rank):stx_gate::Price{};
    const Holding cost=priced?state.planner.holding():Holding{};
    const Totals& c=state.count;
    const stx_gate::Decision& d=state.decision;
    llvm::SmallString<512> storage{};
    llvm::raw_svector_ostream line(storage);
    line<<"READY "<<n<<' '<<static_cast<unsigned>(state.input)<<' '<<c.picks<<' '<<c.choices
        <<' '<<c.changed_first<<' '<<c.generic<<' '<<hard<<' '<<c.predicates<<' '<<c.memory
        <<' '<<c.alias<<' '<<c.strays<<' '<<static_cast<unsigned>(d.verdict)
        <<' '<<d.before.finish.minimum<<' '<<d.before.finish.padded
        <<' '<<d.proposed.finish.minimum<<' '<<d.proposed.finish.padded
        <<' '<<actual.finish.minimum<<' '<<actual.finish.padded;
    line<<' '<<(priced?state.registers.versions:0U)<<' '<<actual.peak.integer<<' '<<actual.peak.vector
        <<' '<<actual.peak.unresolved<<' '<<cost.integer.minimum<<' '<<cost.integer.padded
        <<' '<<cost.vector.minimum<<' '<<cost.vector.padded;
    for (const Position& pos : table) line<<' '<<pos.site;
    line<<'\n';
    llvm::errs()<<storage;
}
} // namespace stx_llvm
