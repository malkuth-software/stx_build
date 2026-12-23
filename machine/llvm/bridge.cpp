// Built as a separate object. No LLVM-owned pointer survives the region.
// This experiment borrows the live DAG after LLVM's target mutations.
#include "bridge.hpp"
#include "window.hpp"
#include <llvm/Analysis/AliasAnalysis.h>
#include <llvm/Analysis/MemoryLocation.h>
#include <llvm/CodeGen/MachineScheduler.h>
#include <llvm/CodeGen/TargetInstrInfo.h>
#include <llvm/CodeGen/TargetRegisterInfo.h>
#include <llvm/CodeGen/TargetSubtargetInfo.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/Support/ErrorHandling.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <limits>
#include <string>
#include <cstdio>
#include <cinttypes>
#include <new>
#include <cstdlib>
#include <optional>
#include <string_view>

namespace stx_machine {
namespace {
using llvm::MachineInstr;
using llvm::MachineOperand;
using llvm::MachineMemOperand;
using llvm::Register;
using llvm::SDep;
using llvm::SUnit;
using GraphOwner=llvm::ScheduleDAGMILive;
using Duration=std::int64_t;
using Object=llvm::json::Object;
using Array=llvm::json::Array;
using Time=std::chrono::steady_clock;

enum class Mode { off, measure, detail, trial, dry, apply, masks, defer, review, selected, memo, statistics };
enum class Skip { none, width, architecture, dependency, barrier, memory, bound, predicate };

[[nodiscard]] Mode configuration() noexcept {
    const char* setting=std::getenv("STX_MACHINE");
    if (!setting) return Mode::off;
    const std::string_view mode(setting);
    if (mode=="measure") return Mode::measure;
    if (mode=="detail") return Mode::detail;
    if (mode=="trial") return Mode::trial;
    if (mode=="dry") return Mode::dry;
    if (mode=="apply") return Mode::apply;
    if (mode=="masks") return Mode::masks;
    if (mode=="defer") return Mode::defer;
    if (mode=="review") return Mode::review;
    if (mode=="selected") return Mode::selected;
    if (mode=="memo") return Mode::memo;
    if (mode=="statistics") return Mode::statistics;
    return Mode::off;
}

[[nodiscard]] Duration now() noexcept {
    const Time::duration since=Time::now().time_since_epoch();
    const std::chrono::nanoseconds value=std::chrono::duration_cast<std::chrono::nanoseconds>(since);
    return value.count();
}

struct Timers {
    Duration build{};
    Duration mask{};
    Duration properties{};
    Duration rank{};
    Duration proof{};
    Duration llvm{};
    Duration picks{};
    Duration calls{};
    Duration overhead{};
};

struct Inventory {
    Count data{};
    Count anti{};
    Count output{};
    Count barriers{};
    Count weak{};
    Count artificial{};
    Count other{};
    Count alias{};
    Count must{};
    Count positive_lag{};
    Count physical{};
    Count implicit_reads{};
    Count implicit_defs{};
    Count flag_reads{};
    Count flag_defs{};
    Count tied{};
    Count early_clobber{};
    Count subregs{};
    Count masks{};
    Count overlapping{};
    Count virtuals{};
    Count classes{};
    Count reads{};
    Count writes{};
    Count atomic{};
    Count ordered{};
    Count unsafe{};
    Count unknown{};
    Count scalable{};
    Count bounded{};
    Count spans{};
    Count branch{};
    Count branch_inputs{};
    Count unbound_branch_inputs{};
    Count pressures{};
    Count entries{};
    Count exits{};
    Count fixed_exit{};
    Count atomic_exit{};
    Count volatile_exit{};
    Count asm_exit{};
    Count fence_exit{};
};

struct Region {
    Count report_line{};
    Graph graph{};
    std::array<Mask,extent> strong{};
    std::array<Mask,extent> alias{};
    std::array<Mask,extent> other_edges{};
    std::array<Mask,extent> multiple{};
    std::array<Access,extent> sizes{};
    Inventory inventory{};
    Bytes line{};
    Skip skip{};
    Count n{};
    Sequence realized{};
    Count front{};
    Count back{};
    Count ties{};
    Count reversed{};
    Timers time{};

    void refuse(const Skip reason) noexcept {
        if (skip==Skip::none) skip=reason;
    }
};

[[nodiscard]] std::optional<Bytes> measurement() noexcept {
    const char* raw=std::getenv("STX_LINE_BYTES");
    if (!raw) return std::nullopt;
    const std::string_view text(raw);
    const char* end=text.data()+text.size();
    Count value=0U;
    const std::from_chars_result read=std::from_chars(raw,end,value);
    if (read.ec!=std::errc{} || read.ptr!=end || !std::has_single_bit(value)) return Bytes{};
    return Bytes{value};
}

// The outer analysis may nominate a subset of regions, never an
// instruction, an edge to remove or a replacement order. The driver
// verifies the compiler, target and input before reusing the selection.
[[nodiscard]] std::string selected_regions(const bool filter) {
    if (!filter) return {};
    const char* input=std::getenv("STX_REGIONS");
    if (!input) return {};
    const std::string_view value(input);
    if (value.size()>65536U || value.find_first_not_of("01")!=std::string_view::npos)
        return {};
    return std::string(value);
}

struct Context {
    std::optional<Bytes> observed{measurement()};
    Mode mode{configuration()};
    bool logging{mode==Mode::measure || mode==Mode::trial || mode==Mode::detail || mode==Mode::review};
    bool filtered{mode==Mode::selected || mode==Mode::review};
    bool cached{mode==Mode::memo || mode==Mode::statistics};
    bool lazy{mode==Mode::defer || cached};
    bool guiding{mode==Mode::apply || mode==Mode::trial || lazy || filtered};
    std::string regions{selected_regions(filtered)};
    bool admitted{};
    bool pending{};
    const GraphOwner* owner{};
    std::optional<Workspace> workspace{};
    std::optional<RankTable> table{};
    Decision decision{Failure::shape};
    Proposal proposed{Failure::shape};
    Region region{};
    Duration phase{};
    Duration before_pick{};
    Count ordinal{};
};

// LLVM may schedule on multiple workers. Each thread owns its own
// reusable buffers. A nested invocation gets the normal LLVM policy.
thread_local Context context{};

[[nodiscard]] bool mapped(const GraphOwner& dag,const SUnit& unit) noexcept {
    const Count i=unit.NodeNum;
    const bool result=i<dag.SUnits.size() && &dag.SUnits[i]==&unit;
    return result;
}

void add_edge(Inventory& x,const SDep& edge) {
    switch (edge.getKind()) {
    case SDep::Data: ++x.data; break;
    case SDep::Anti: ++x.anti; break;
    case SDep::Output: ++x.output; break;
    case SDep::Order:
        if (edge.isNormalMemory()) {
            if (edge.isMustAlias()) ++x.must;
            else ++x.alias;
        } else if (edge.isBarrier()) ++x.barriers;
        else if (edge.isWeak()) ++x.weak;
        else if (edge.isArtificial()) ++x.artificial;
        else ++x.other;
        break;
    }
    x.positive_lag+=static_cast<Count>(edge.getLatency()!=0U);
}

// No search over operands to reconstruct a DAG. Keep all internal
// precedence including weak preferences in the proposed sequence.
// Only value and memory edges also wait for modeled completion.
void project(const GraphOwner& dag,Region& r) {
    const std::size_t size=dag.SUnits.size();
    if (size>std::numeric_limits<Count>::max()) {
        r.refuse(Skip::width);
        return;
    }
    r.n=static_cast<Count>(size);
    const llvm::Triple& triple=dag.MF.getTarget().getTargetTriple();
    if (triple.isAArch64()) r.graph.architecture=Architecture::arm64;
    else if (triple.getArch()==llvm::Triple::x86_64) r.graph.architecture=Architecture::x86_64;
    else r.refuse(Skip::architecture);
    if (size<2U || size>extent) r.refuse(Skip::width);
    if (r.skip!=Skip::none) return;
    r.graph.size=r.n;
    r.realized.size=r.n;
    r.back=r.n;
    bool barrier=false;
    for (Count i=0;i<r.n;++i) {
        const SUnit& su=dag.SUnits[i];
        if (su.NodeNum!=i || !su.getInstr()) {
            r.refuse(Skip::dependency);
            return;
        }
        Operation& op=r.graph.nodes[i];
        for (const SDep& edge : su.Preds) {
            const SUnit* src=edge.getSUnit();
            if (src==&dag.EntrySU) continue;
            if (!src || !mapped(dag,*src) || (*src).NodeNum>=i) {
                r.refuse(Skip::dependency);
                return;
            }
            const Mask bit=flag((*src).NodeNum);
            barrier|=edge.isBarrier();
            if (edge.getKind()==SDep::Data || edge.isNormalMemory() || edge.isBarrier()) op.wait|=bit;
            if (!edge.isWeak()) r.strong[i]|=bit;
            r.multiple[i]|=op.prior&bit;
            op.prior|=bit;
            if (edge.isNormalMemory() && !edge.isMustAlias()) r.alias[i]|=bit;
            else r.other_edges[i]|=bit;
        }
    }
    if (barrier) r.refuse(Skip::barrier);
}

[[nodiscard]] bool blocked(const MachineInstr& m) {
    const bool effect=m.isInlineAsm() || m.isCall() || m.isBarrier() || m.isTerminator() ||
        m.isBundled() || m.isPHI() || m.isPosition() || m.isMetaInstruction() ||
        m.hasUnmodeledSideEffects() || m.isConvergent() || m.mayRaiseFPException();
    return effect;
}

[[nodiscard]] bool flag_register(const GraphOwner& dag,const Register reg) {
    if (!reg.isPhysical()) return false;
    const llvm::StringRef name=(*dag.TRI).getName(reg.asMCReg());
    const bool found=name=="NZCV" || name=="EFLAGS";
    return found;
}

// ExitSU also has live-out uses. Require a real branch operand and an
// overlapping assigned data edge. Never take all exit predecessors.
void condition(const GraphOwner& dag,Region& r) {
    const MachineInstr* bottom=dag.ExitSU.getInstr();
    if (!bottom) return;
    const MachineInstr& branch=*bottom;
    if (context.logging) {
        r.inventory.fixed_exit=static_cast<Count>(blocked(branch) || branch.hasOrderedMemoryRef());
        r.inventory.asm_exit=static_cast<Count>(branch.isInlineAsm());
        const llvm::StringRef opcode=(*dag.TII).getName(branch.getOpcode());
        r.inventory.fence_exit=static_cast<Count>(opcode.contains("FENCE") || opcode=="DMB" || opcode=="DSB");
        for (const MachineMemOperand* memory : branch.memoperands()) {
            r.inventory.atomic_exit+=static_cast<Count>((*memory).isAtomic());
            r.inventory.volatile_exit+=static_cast<Count>((*memory).isVolatile());
        }
    }
    if (!branch.isConditionalBranch()) return;
    ++r.inventory.branch;
    for (const MachineOperand& use : branch.operands()) {
        if (!use.isReg() || !use.readsReg() || !use.getReg()) continue;
        const Register reg=use.getReg();
        ++r.inventory.branch_inputs;
        Mask matching=0U;
        for (const SDep& e : dag.ExitSU.Preds) {
            const SUnit* src=e.getSUnit();
            if (!e.isAssignedRegDep() || !src || !mapped(dag,*src)) continue;
            if ((*dag.TRI).regsOverlap(e.getReg(),reg)) matching|=flag((*src).NodeNum);
        }
        if (!matching) ++r.inventory.unbound_branch_inputs;
        r.graph.predicate|=matching;
    }
    // A partial set must never be mistaken for a complete predicate.
    if (r.inventory.unbound_branch_inputs) r.graph.predicate=0U;
}

[[nodiscard]] Unit resource(const GraphOwner& dag,const MachineInstr& mi) {
    if (mi.mayStore()) return Unit::write;
    if (mi.mayLoad()) return Unit::read;
    const llvm::StringRef op=(*dag.TII).getName(mi.getOpcode());
    if (op.starts_with("SDIV") || op.starts_with("UDIV") || op.starts_with("IDIV") ||
        op.starts_with("DIV")) return Unit::divide;
    if (op.starts_with("MUL") || op.starts_with("IMUL") || op.starts_with("MADD") ||
        op.starts_with("MSUB") || op.starts_with("SMUL") || op.starts_with("UMUL"))
        return Unit::product;
    return Unit::simple;
}

void annotate(const GraphOwner& dag,Region& r) {
    // An explicitly measured line width takes precedence over LLVM's
    // target-wide default. Unknown width cannot justify a memory price.
    r.report_line=dag.MF.getSubtarget().getCacheLineSize();
    r.line=context.observed.value_or(Bytes{r.report_line});
    const Transfers transfer{r.line};
    condition(dag,r);
    if (r.inventory.unbound_branch_inputs || (r.inventory.branch && !r.graph.predicate))
        r.refuse(Skip::predicate);
    for (Count i=0;i<r.n;++i) {
        const MachineInstr& mi=*dag.SUnits[i].getInstr();
        if (blocked(mi)) {
            r.refuse(Skip::barrier);
            ++r.inventory.unsafe;
        }
        Operation& op=r.graph.nodes[i];
        op.kind=resource(dag,mi);
        Access& a=r.sizes[i];
        if (mi.mayLoadOrStore()) {
            r.inventory.reads+=static_cast<Count>(mi.mayLoad());
            r.inventory.writes+=static_cast<Count>(mi.mayStore());
            if (mi.hasOrderedMemoryRef() || (mi.mayLoad() && mi.mayStore())) {
                ++r.inventory.ordered;
                r.refuse(Skip::memory);
            }
            if (mi.memoperands().size()==1U) {
                const MachineMemOperand& m=**mi.memoperands_begin();
                const llvm::LocationSize size=m.getSize();
                if (size.hasValue() && size.isPrecise() && !size.isScalable())
                    a.width=Bytes{size.getValue().getFixedValue()};
                if (size.isScalable()) ++r.inventory.scalable;
                a.alignment=Bytes{m.getAlign().value()};
            }
            for (const MachineMemOperand* memory : mi.memoperands()) {
                if ((*memory).isAtomic()) ++r.inventory.atomic;
                if ((*memory).isVolatile() || (*memory).isAtomic()) r.refuse(Skip::memory);
            }
            if (!a.width.value) ++r.inventory.unknown;
            else {
                ++r.inventory.bounded;
                const Coverage lines=footprint(a,r.line);
                const Lines* span=std::get_if<Lines>(&lines);
                if (span && (*span).maximum>1U) ++r.inventory.spans;
            }
        }
        const Range charge=duration(op.kind,a,transfer);
        if (const Times* value=std::get_if<Times>(&charge)) op.time=*value;
        else r.refuse(Skip::bound);
    }
}

// The next inspection is deliberately out of the timed handoff.
// No architecture constraint is copied or re-created in Priroda.
void inventory(const GraphOwner& dag,Region& r) {
    Inventory& b=r.inventory;
    if (dag.isTrackingPressure()) {
        const llvm::IntervalPressure& p=dag.getRegPressure();
        b.pressures=static_cast<Count>(p.MaxSetPressure.size());
        b.entries=static_cast<Count>(p.LiveInRegs.size());
        b.exits=static_cast<Count>(p.LiveOutRegs.size());
    }
    for (const SUnit& su : dag.SUnits) {
        const MachineInstr& mi=*su.getInstr();
        for (const SDep& e : su.Preds) {
            if (e.getSUnit()==&dag.EntrySU) continue;
            add_edge(b,e);
        }
        for (const MachineOperand& op : mi.operands()) {
            if (op.isRegMask()) ++b.masks;
            if (!op.isReg() || !op.getReg()) continue;
            const Register reg=op.getReg();
            b.tied+=static_cast<Count>(op.isTied());
            b.early_clobber+=static_cast<Count>(op.isDef() && op.isEarlyClobber());
            b.subregs+=static_cast<Count>(op.getSubReg()!=0U);
            if (reg.isVirtual()) {
                ++b.virtuals;
                if (dag.MRI.getRegClassOrNull(reg)) ++b.classes;
                continue;
            }
            ++b.physical;
            const bool flags=flag_register(dag,reg);
            if (op.isImplicit()) {
                b.implicit_defs+=static_cast<Count>(op.isDef());
                b.implicit_reads+=static_cast<Count>(op.readsReg());
            }
            b.flag_defs+=static_cast<Count>(flags && op.isDef());
            b.flag_reads+=static_cast<Count>(flags && op.readsReg());
            if (!op.readsReg()) continue;
            for (const SDep& e : su.Preds) {
                if (!e.isAssignedRegDep()) continue;
                const Register from=e.getReg();
                if (from.isPhysical() && from!=reg && (*dag.TRI).regsOverlap(from,reg))
                    ++b.overlapping;
            }
        }
    }
}
} // namespace
} // namespace stx_machine

namespace stx_machine {
namespace {
[[nodiscard]] const char* name(const Skip skip) noexcept {
    switch (skip) {
    case Skip::none: return "priced";
    case Skip::width: return "outside_window";
    case Skip::architecture: return "architecture";
    case Skip::dependency: return "edge_shape";
    case Skip::barrier: return "barrier";
    case Skip::memory: return "ordered_memory";
    case Skip::bound: return "unbounded";
    case Skip::predicate: return "unresolved_predicate";
    }
    return "unknown";
}

[[nodiscard]] const char* problem(const Failure id) noexcept {
    switch (id) {
    case Failure::regression: return "loses";
    case Failure::unchanged: return "neutral";
    case Failure::paths: return "limit";
    case Failure::edge: return "constraint";
    case Failure::refusal: return "refused";
    default: return "unpriced";
    }
}

[[nodiscard]] Array indices(const Sequence& s) {
    Array result{};
    for (Count i=0;i<s.size;++i) result.push_back(s.sites[i].index);
    return result;
}

[[nodiscard]] Object price_row(const Difference& d) {
    return Object{{"before",d.baseline.finish},{"after",d.proposal.finish},
                  {"predicate_before",d.baseline.predicate},{"predicate_after",d.proposal.predicate},
                  {"worst_finish",d.worst.finish},{"worst_predicate",d.worst.predicate},
                  {"finish_mask",d.worst_finish},{"predicate_mask",d.worst_predicate},
                  {"supports",d.supports}};
}

[[nodiscard]] Object evaluate(const Graph& g,const Sequence& earlier_order,const Sequence& later) {
    const Comparison result=compare(g,earlier_order,later);
    if (const Difference* d=std::get_if<Difference>(&result)) return price_row(*d);
    return Object{{"skip",problem(std::get<Failure>(result))}};
}

[[nodiscard]] Object location(const GraphOwner& dag,const Count i) {
    const MachineInstr& mi=*dag.SUnits[i].getInstr();
    Object item{{"site",i},{"opcode",(*dag.TII).getName(mi.getOpcode()).str()}};
    const llvm::DebugLoc& loc=mi.getDebugLoc();
    if (loc) {
        item["file"]=llvm::sys::path::filename((*loc.get()).getFilename()).str();
        item["line"]=loc.getLine();
        item["column"]=loc.getCol();
    }
    return item;
}

// An extra alias query is diagnostic only. A shared underlying object,
// TypeSize lower bound or identical spelling is never a no-alias proof.
// The pointer in MachinePointerInfo may be a base plus a displacement.
[[nodiscard]] const char* relation(const MachineInstr& a,const MachineInstr& b,llvm::AAResults* aa) {
    if (a.memoperands().size()!=1U || b.memoperands().size()!=1U) return "no_location";
    const MachineMemOperand& x=**a.memoperands_begin();
    const MachineMemOperand& y=**b.memoperands_begin();
    if (x.isAtomic() || y.isAtomic() || x.isVolatile() || y.isVolatile()) return "ordered";
    const llvm::Value* u=x.getValue();
    const llvm::Value* v=y.getValue();
    if (!u || !v || !(*(*u).getType()).isPointerTy() || !(*(*v).getType()).isPointerTy())
        return "no_ir_origin";
    if (!x.getSize().hasValue() || !y.getSize().hasValue() || !x.getSize().isPrecise() ||
        !y.getSize().isPrecise() || x.getSize().isScalable() || y.getSize().isScalable())
        return "unknown_extent";
    if (u==v && x.getOffset()==y.getOffset()) return "same_origin";
    if (x.getOffset()!=0 || y.getOffset()!=0) return "displaced";
    if (!aa) return "no_aa";
    const llvm::MemoryLocation first(u,x.getSize(),x.getAAInfo());
    const llvm::MemoryLocation second(v,y.getSize(),y.getAAInfo());
    const llvm::AliasResult answer=(*aa).alias(first,second);
    if (answer==llvm::AliasResult::NoAlias) return "no_alias";
    if (answer==llvm::AliasResult::MustAlias) return "must_alias";
    if (answer==llvm::AliasResult::PartialAlias) return "partial_alias";
    return "may_alias";
}

[[nodiscard]] Array alias_rows(const GraphOwner& dag,const Region& r,llvm::AAResults* aa) {
    Array rows{};
    const Sequence identity=original(r.graph.size);
    for (Count i=0;i<r.graph.size;++i) {
        for (Mask edges=r.alias[i];edges;edges&=edges-1U) {
            const Count j=static_cast<Count>(std::countr_zero(edges));
            const MachineInstr& x=*dag.SUnits[j].getInstr();
            const MachineInstr& y=*dag.SUnits[i].getInstr();
            const bool sole=((r.multiple[i]|r.other_edges[i])&flag(j))==0U;
            Object row{{"from",location(dag,j)},{"to",location(dag,i)},
                       {"query",relation(x,y,aa)},{"sole",sole}};
            if (sole && r.skip==Skip::none) {
                // Hold instruction order fixed. Only a private diagnostic
                // copy loses the wait. No edited graph leaves this function.
                Graph alternative=r.graph;
                alternative.nodes[i].wait&=~flag(j);
                const Price start=nominal(r.graph,identity);
                const Price finish=nominal(alternative,identity);
                const Clock* a=std::get_if<Clock>(&start);
                const Clock* b=std::get_if<Clock>(&finish);
                if (a && b) {
                    row["if_independent"]=(*a).finish-(*b).finish;
                    row["if_predicate"]=(*a).predicate-(*b).predicate;
                }
            }
            rows.push_back(std::move(row));
        }
    }
    return rows;
}

[[nodiscard]] Object details(const GraphOwner& dag,const Region& r,llvm::AAResults* aa) {
    Array ops{};
    for (Count i=0;i<r.graph.size;++i) {
        const Operation& op=r.graph.nodes[i];
        Object row=location(dag,i);
        const MachineInstr& mi=*dag.SUnits[i].getInstr();
        Array physical{};
        Array classes{};
        for (const MachineOperand& operand : mi.operands()) {
            if (!operand.isReg() || !operand.getReg()) continue;
            const Register reg=operand.getReg();
            if (reg.isVirtual()) {
                const llvm::TargetRegisterClass* rc=dag.MRI.getRegClassOrNull(reg);
                if (rc) classes.push_back((*dag.TRI).getRegClassName(rc));
                continue;
            }
            const llvm::StringRef spelling=(*dag.TRI).getName(reg.asMCReg());
            physical.push_back(Object{{"name",spelling.str()},{"implicit",operand.isImplicit()},
                {"read",operand.readsReg()},{"def",operand.isDef()},{"tied",operand.isTied()}});
        }
        row["physical"]=std::move(physical);
        row["classes"]=std::move(classes);
        row["prior"]=op.prior;
        row["wait"]=op.wait;
        row["strong"]=r.strong[i];
        row["service"]=static_cast<unsigned>(op.kind);
        row["predicate"]=(r.graph.predicate&flag(i))!=0U;
        if (op.time.high!=0U) row["ticks"]=Array{op.time.low,op.time.usual,op.time.high};
        else row["ticks"]=nullptr;
        if (r.sizes[i].width.value) {
            row["bytes"]=r.sizes[i].width.value;
            row["alignment"]=r.sizes[i].alignment.value;
        }
        ops.push_back(std::move(row));
    }
    Object info{{"ops",std::move(ops)},{"alias",alias_rows(dag,r,aa)},
                {"function",dag.MF.getName().str()}};
    const MachineInstr* exit=dag.ExitSU.getInstr();
    if (exit) info["exit"]=(*dag.TII).getName((*exit).getOpcode()).str();
    return info;
}

[[nodiscard]] Object counters(const Inventory& b) {
    return Object{{"data",b.data},{"anti",b.anti},{"output",b.output},
      {"barriers",b.barriers},{"weak",b.weak},{"artificial",b.artificial},{"other",b.other},
      {"may",b.alias},{"must",b.must},{"positive_lag",b.positive_lag},
      {"physical",b.physical},{"implicit_reads",b.implicit_reads},{"implicit_defs",b.implicit_defs},
      {"flag_reads",b.flag_reads},{"flag_defs",b.flag_defs},{"tied",b.tied},
      {"early_clobber",b.early_clobber},{"subregs",b.subregs},{"regmasks",b.masks},
      {"overlap",b.overlapping},{"virtual",b.virtuals},{"classes",b.classes},
      {"reads",b.reads},{"writes",b.writes},{"atomic",b.atomic},{"ordered",b.ordered},
      {"unsafe",b.unsafe},{"unknown",b.unknown},{"scalable",b.scalable},
      {"bounded",b.bounded},{"spans",b.spans},{"branch",b.branch},
      {"branch_inputs",b.branch_inputs},{"missing_inputs",b.unbound_branch_inputs},
      {"pressure_sets",b.pressures},{"live_in",b.entries},{"live_out",b.exits},
      {"fixed_exits",b.fixed_exit},{"atomic_exits",b.atomic_exit},{"asm_exits",b.asm_exit},
      {"volatile_exits",b.volatile_exit},{"fence_exits",b.fence_exit}};
}

[[nodiscard]] bool strong_order(const Region& r) noexcept {
    Mask issued=0U;
    Mask conflict=0U;
    for (Count k=0;k<r.realized.size;++k) {
        const Count i=r.realized.sites[k].index;
        if (i>=r.n) return false;
        conflict|=r.strong[i]&~issued;
        conflict|=issued&flag(i);
        issued|=flag(i);
    }
    const bool ok=conflict==0U && r.front==r.back;
    return ok;
}

void log_region(const GraphOwner& dag,Region& r,llvm::AAResults* aa) {
    const Timers& t=r.time;
    Object timing{{"dag",t.build},{"mask",t.mask},{"properties",t.properties},
                  {"rank",t.rank},{"screen",t.proof},{"scheduler",t.llvm},
                  {"picks",t.picks},{"clock",t.overhead},{"pick_calls",t.calls}};
    Object out{{"id",context.ordinal},{"n",r.n},{"status",name(r.skip)},
               {"timing",std::move(timing)},{"ties",r.ties},{"reversed",r.reversed}};
    if (r.graph.size && r.skip!=Skip::dependency) {
        if (!strong_order(r)) llvm::report_fatal_error("Priroda observed a lost LLVM dependency");
        inventory(dag,r);
        out["line"]=r.line.value;
        out["target_line"]=r.report_line;
        out["traced_pressure"]=dag.isTrackingPressure();
        out["predicate"]=r.graph.predicate;
        out["facts"]=counters(r.inventory);
        if (context.mode==Mode::detail || context.mode==Mode::trial || context.mode==Mode::review)
            out["details"]=details(dag,r,aa);
    }
    if (r.skip==Skip::none) {
        const Sequence input=original(r.n);
        out["actual"]=indices(r.realized);
        out["actual_price"]=evaluate(r.graph,input,r.realized);
        const Plan* approved=std::get_if<Plan>(&context.decision);
        out["screen"]=approved?"accepted":problem(std::get<Failure>(context.decision));
        const Sequence* suggested=std::get_if<Sequence>(&context.proposed);
        if (suggested) {
            out["candidate"]=indices(*suggested);
            out["vs_input"]=evaluate(r.graph,input,*suggested);
            out["vs_llvm"]=evaluate(r.graph,r.realized,*suggested);
        }
        if (context.mode==Mode::detail) {
            const Proposal fixed=(*context.workspace).suggest(r.graph,Goal::ordinary);
            const Proposal spread=(*context.workspace).suggest(r.graph,Goal::spread);
            if (const Sequence* p=std::get_if<Sequence>(&fixed)) {
                out["fixed"]=indices(*p);
                out["fixed_vs_input"]=evaluate(r.graph,input,*p);
                out["fixed_vs_llvm"]=evaluate(r.graph,r.realized,*p);
            }
            if (const Sequence* p=std::get_if<Sequence>(&spread)) {
                out["spread"]=indices(*p);
                out["spread_vs_llvm"]=evaluate(r.graph,r.realized,*p);
            }
        }
    }
    llvm::SmallString<2048> buffer{};
    llvm::raw_svector_ostream stream(buffer);
    stream << llvm::json::Value(std::move(out)) << '\n';
    std::fputs("PRIRODA ",stderr);
    const std::size_t n=std::fwrite(buffer.data(),1U,buffer.size(),stderr);
    if (n!=buffer.size()) llvm::report_fatal_error("Priroda counter output failed");
}
} // namespace
} // namespace stx_machine

namespace stx_machine {
Session::Session(const GraphOwner& owner) noexcept : owner_(owner) {
    if (context.mode==Mode::off || context.owner) return;
    const Count id=context.ordinal;
    if (id==std::numeric_limits<Count>::max()) return;
    ++context.ordinal;
    context.admitted=!context.filtered || (id<context.regions.size() && context.regions[id]=='1');
    if (!context.admitted && !context.logging) return;
    active_=true;
    context.owner=&owner_;
    context.decision=Failure::shape;
    context.proposed=Failure::shape;
    context.pending=context.lazy;
    if (!context.pending) context.region=Region{};
    if (context.logging) context.phase=now();
}

Session::~Session() {
    if (active_) context.owner=nullptr;
}

namespace {
void consult(const GraphOwner& owner) {
    Region& r=context.region;
    const bool log=context.logging;
    const Duration dag=log?now():0;
    if (log) r.time.build=dag-context.phase;
    project(owner,r);
    const Duration masked=log?now():0;
    if (log) r.time.mask=masked-dag;
    if (context.mode==Mode::masks) return;
    if (r.skip!=Skip::none && !(log && r.skip==Skip::barrier)) return;
    annotate(owner,r);
    const Duration metadata=log?now():0;
    if (log) r.time.properties=metadata-masked;
    if (r.skip!=Skip::none) return;
    try {
        if (!context.workspace) context.workspace.emplace();
        if (context.cached && !context.table) context.table.emplace();
    } catch (const std::bad_alloc&) {
        r.refuse(Skip::bound);
        return;
    }
    if (context.cached) {
        context.decision=(*context.table).advise(r.graph,*context.workspace);
        if (context.mode==Mode::statistics) {
            const Reuse counts=(*context.table).counts();
            std::fprintf(stderr,"REUSE %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
                         counts.queries,counts.hits,counts.evictions);
        }
        return;
    }
    if (context.lazy) {
        context.decision=(*context.workspace).advise(r.graph);
        return;
    }
    const Goal policy=r.graph.predicate?Goal::predicate:Goal::spread;
    context.proposed=(*context.workspace).suggest(r.graph,policy);
    const Duration ranked=log?now():0;
    if (log) r.time.rank=ranked-metadata;
    if (const Sequence* order=std::get_if<Sequence>(&context.proposed)) {
        const Sequence input=original(r.n);
        context.decision=Plan::screen(r.graph,input,*order);
    } else {
        context.decision=std::get<Failure>(context.proposed);
    }
    if (log) r.time.proof=now()-ranked;
}
} // namespace

void Session::observe(llvm::AAResults* alias) {
    if (!active_ || context.pending) return;
    alias_=alias;
    consult(owner_);
}

void Session::start() noexcept {
    if (active_ && context.logging) context.phase=now();
}

void Session::picking() noexcept {
    if (!active_ || !context.logging) return;
    const Duration gap=now();
    const Duration pick=now();
    context.region.time.overhead+=pick-gap;
    context.before_pick=pick;
}

void Session::picked(const SUnit& instruction,const bool top) {
    if (!active_ || !context.logging) return;
    const Duration picked_at=now();
    Region& r=context.region;
    r.time.picks+=picked_at-context.before_pick;
    ++r.time.calls;
    if (!r.graph.size || r.skip==Skip::dependency) return;
    if (r.front==r.back || !mapped(owner_,instruction) ||
        (top?!instruction.isTopReady():!instruction.isBottomReady()))
        llvm::report_fatal_error("Priroda observed an unavailable scheduling unit");
    const Count slot=top?r.front++:--r.back;
    r.realized.sites[slot]=Site{instruction.NodeNum};
}

void Session::finish() {
    if (!active_ || !context.logging) return;
    Region& r=context.region;
    r.time.llvm=now()-context.phase;
    log_region(owner_,r,alias_);
}

bool earlier(const llvm::ScheduleDAGMI& owner,const unsigned candidate,
             const unsigned incumbent,const bool top) noexcept {
    const bool baseline=top?candidate<incumbent:candidate>incumbent;
    if (context.owner!=&owner) return baseline;
    if (context.pending) {
        context.pending=false;
        context.region=Region{};
        consult(*context.owner);
    }
    const Plan* suggestion=std::get_if<Plan>(&context.decision);
    if (!suggestion || candidate>=(*suggestion).size() || incumbent>=(*suggestion).size())
        return baseline;
    const Count incoming=(*suggestion).rank(Site{candidate});
    const Count previous=(*suggestion).rank(Site{incumbent});
    const bool prefer=top?incoming<previous:incoming>previous;
    if (context.logging) {
        ++context.region.ties;
        context.region.reversed+=static_cast<Count>(prefer!=baseline);
    }
    return context.guiding && context.admitted?prefer:baseline;
}
} // namespace stx_machine
