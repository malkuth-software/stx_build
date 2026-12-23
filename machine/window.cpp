#include "window.hpp"

#include <algorithm>
#include <bit>
#include <limits>

namespace stx_machine {
namespace {
using Wide=std::uint64_t;
using stx_priroda::Budget;
using stx_priroda::Kind;
using stx_priroda::Bank;
constexpr Count absent=extent;
static_assert(extent<32U && path_limit==std::numeric_limits<Wide>::digits);
static_assert((extent+2U)*charge_limit+extent<std::numeric_limits<std::int32_t>::max());

[[nodiscard]] bool valid_times(const Times& cost) noexcept {
    const bool valid=cost.low>0U && cost.low<=cost.usual && cost.usual<=cost.high &&
                     cost.high<=charge_limit;
    return valid;
}

[[nodiscard]] bool valid(const Graph& g) noexcept {
    if (!g.size || g.size>extent || (g.predicate>>g.size)!=0U) return false;
    if (g.architecture!=Architecture::arm64 && g.architecture!=Architecture::x86_64) return false;
    for (Count i=0;i<g.size;++i) {
        const Operation& op=g.nodes[i];
        if (op.kind>Unit::write || !valid_times(op.time) || op.release>charge_limit ||
            op.demand>charge_limit || (op.prior>>i) || (op.wait&~op.prior)) return false;
    }
    return true;
}

// Each row reads launch dates (plus one tick) from at most three
// older slots. Slot 'absent' holds zero. Resource separation constrains
// start dates only. A genuine data edge also waits for completion.
struct Slot {
    Count issue{absent};
    Count memory{absent};
    Count exclusive{absent};
    Count node{};
    Count use_predicate{};
};
struct Calendar {
    std::array<Slot,extent> slots{};
};

[[nodiscard]] Calendar calendar(const Graph& g,const Sequence& sequence) noexcept {
    const Budget limits=stx_priroda::budget(g.architecture);
    Calendar result{};
    std::array<Count,extent> memory{};
    Count requests=0U;
    Count heavy=absent;
    Count store=absent;
    for (Count k=0;k<g.size;++k) {
        const Count i=sequence.sites[k].index;
        Slot& row=result.slots[k];
        row.node=i;
        row.use_predicate=0U-((g.predicate>>i)&1U);
        if (k>=limits.issue) row.issue=sequence.sites[k-limits.issue].index;
        const Unit kind=g.nodes[i].kind;
        if (kind==Unit::read || kind==Unit::write) {
            if (requests>=limits.memory) row.memory=memory[requests-limits.memory];
            memory[requests]=i;
            ++requests;
            if (kind==Unit::write) {
                row.exclusive=store;
                store=i;
            }
        }
        if (kind==Unit::product || kind==Unit::divide) {
            row.exclusive=heavy;
            heavy=i;
        }
    }
    return result;
}

using Charges=std::array<Count,extent>;
[[nodiscard]] Clock replay(const Graph& g,const Calendar& cal,const Charges& delays) noexcept {
    std::array<Count,extent> end{};
    std::array<Count,extent+1U> next{};
    Count last=0U;
    Clock total{};
    for (Count k=0;k<g.size;++k) {
        const Slot& slot=cal.slots[k];
        const Count i=slot.node;
        const Operation& op=g.nodes[i];
        const Count device=std::max(next[slot.memory],next[slot.exclusive]);
        const Count ready=std::max(op.release,next[slot.issue]);
        last=std::max(last,std::max(device,ready));
        for (Mask pending=op.wait;pending;pending&=pending-1U) {
            const Count parent=static_cast<Count>(std::countr_zero(pending));
            last=std::max(last,end[parent]);
        }
        next[i]=last+1U;
        end[i]=last+delays[i];
        total.finish=std::max(total.finish,end[i]+op.demand);
        total.predicate=std::max(total.predicate,end[i]&slot.use_predicate);
    }
    return total;
}

// An affine path uses each variable at most once, since a value can
// enter the date expression only through an earlier operation. Store
// all sets of variables reachable on a path, ignoring constant offsets.
// Earlier launch paths are also paths into the current start because
// the calendar is in order. A new variable creates distinct supports.
struct Paths {
    std::array<Mask,path_limit> sets{};
    Count count{1U};

    [[nodiscard]] bool collect(const Graph& g,const Sequence& sequence) noexcept {
        std::array<Wide,extent> done{};
        Wide start=1U;
        for (Count k=0;k<g.size;++k) {
            const Count i=sequence.sites[k].index;
            const Operation& op=g.nodes[i];
            for (Mask m=op.wait;m;m&=m-1U) {
                const Count parent=static_cast<Count>(std::countr_zero(m));
                start|=done[parent];
            }
            if (op.time.low==op.time.high) {
                done[i]=start;
                continue;
            }
            const Count extra=static_cast<Count>(std::popcount(start));
            if (extra>path_limit-count) return false;
            Wide created=0U;
            for (Wide m=start;m;m&=m-1U) {
                const Count p=static_cast<Count>(std::countr_zero(m));
                sets[count]=sets[p]|flag(i);
                created|=Wide{1}<<count;
                ++count;
            }
            done[i]=created;
        }
        return true;
    }
};

void usual(const Graph& g,Charges& costs) noexcept {
    for (Count i=0;i<g.size;++i) costs[i]=g.nodes[i].time.usual;
}

void corner(const Graph& g,const Mask slow,Charges& costs) noexcept {
    for (Count i=0;i<g.size;++i) {
        const Times& t=g.nodes[i].time;
        const Count bit=(slow>>i)&1U;
        costs[i]=t.low+bit*(t.high-t.low);
    }
}

[[nodiscard]] std::int32_t change(const Count after,const Count before) noexcept {
    const std::int32_t delta=static_cast<std::int32_t>(after)-static_cast<std::int32_t>(before);
    return delta;
}

[[nodiscard]] Kind proxy(const Unit kind) noexcept {
    switch (kind) {
    case Unit::simple: return Kind::compute;
    case Unit::product: return Kind::multiply;
    case Unit::divide: return Kind::divide;
    case Unit::read:
    case Unit::write:
        // Both reserve a memory issue slot. Only the supplied LLVM
        // mask describes ordering. The independent replay also enforces
        // one store launch per tick. No extra register is made live.
        return Kind::load;
    default: return Kind::opaque;
    }
}
} // namespace

Mask flag(const Count index) noexcept {
    if (index>=extent) return 0U;
    const Mask result=Mask{1}<<index;
    return result;
}

Coverage footprint(const Access access,const Bytes line) noexcept {
    if (!access.width.value) return Failure::unknown_width;
    if (!std::has_single_bit(line.value)) return Failure::unknown_line;
    if (!std::has_single_bit(access.alignment.value)) return Failure::shape;
    const Wide n=access.width.value-1U;
    const Wide least=n/line.value;
    if (least>=charge_limit) return Failure::overflow;
    // The largest possible first-byte offset is L - min(L,alignment).
    const Wide alignment=std::min(line.value,access.alignment.value);
    const Count more=static_cast<Count>(n%line.value>=alignment);
    const Count lower=static_cast<Count>(least)+1U;
    return Lines{lower,lower+more};
}

Range duration(const Unit kind,const Access access,const Transfers& transport) noexcept {
    switch (kind) {
    case Unit::simple: return Times{1U,1U,1U};
    case Unit::product: return Times{3U,3U,3U};
    case Unit::divide: return Times{12U,12U,12U};
    case Unit::read:
    case Unit::write: break;
    default: return Failure::unsupported;
    }
    const Coverage span=footprint(access,transport.line);
    if (const Failure* error=std::get_if<Failure>(&span)) return *error;
    const Lines limits=std::get<Lines>(span);
    const Times cost=kind==Unit::write?transport.write:transport.fetch;
    if (!valid_times(cost)) return Failure::shape;
    if (limits.maximum>charge_limit/cost.high) return Failure::overflow;
    return Times{limits.minimum*cost.low,limits.minimum*cost.usual,limits.maximum*cost.high};
}

Sequence original(const Count count) noexcept {
    Sequence sequence{};
    if (count>extent) return sequence;
    sequence.size=count;
    for (Count i=0;i<count;++i) sequence.sites[i]=Site{i};
    return sequence;
}

bool legal(const Graph& graph,const Sequence& order) noexcept {
    if (!valid(graph) || order.size!=graph.size) return false;
    Mask issued=0U;
    Mask conflict=0U;
    for (Count i=0;i<order.size;++i) {
        const Count site=order.sites[i].index;
        if (site>=graph.size) return false;
        const Mask bit=flag(site);
        conflict|=issued&bit;
        conflict|=graph.nodes[site].prior&~issued;
        issued|=bit;
    }
    const bool ok=conflict==0U;
    return ok;
}

Price nominal(const Graph& graph,const Sequence& order) noexcept {
    if (!legal(graph,order)) return Failure::edge;
    Charges costs{};
    usual(graph,costs);
    const Calendar dates=calendar(graph,order);
    return replay(graph,dates,costs);
}

Price extreme(const Graph& graph,const Sequence& order,const Mask slow) noexcept {
    if (!legal(graph,order) || (slow>>graph.size)) return Failure::edge;
    Charges costs{};
    corner(graph,slow,costs);
    const Calendar dates=calendar(graph,order);
    return replay(graph,dates,costs);
}

Comparison compare(const Graph& graph,const Sequence& before,const Sequence& after) noexcept {
    if (!legal(graph,before) || !legal(graph,after)) return Failure::edge;
    Paths paths{};
    if (!paths.collect(graph,after)) return Failure::paths;
    const Calendar first=calendar(graph,before);
    const Calendar second=calendar(graph,after);
    Charges costs{};
    usual(graph,costs);
    Difference result{};
    result.supports=paths.count;
    result.baseline=replay(graph,first,costs);
    result.proposal=replay(graph,second,costs);
    constexpr std::int32_t floor=std::numeric_limits<std::int32_t>::min();
    result.worst=Delta{floor,floor};
    for (Count k=0;k<paths.count;++k) {
        const Mask mask=paths.sets[k];
        corner(graph,mask,costs);
        const Clock a=replay(graph,first,costs);
        const Clock b=replay(graph,second,costs);
        const std::int32_t time=change(b.finish,a.finish);
        const std::int32_t decision=change(b.predicate,a.predicate);
        if (time>result.worst.finish) {
            result.worst.finish=time;
            result.worst_finish=mask;
        }
        if (decision>result.worst.predicate) {
            result.worst.predicate=decision;
            result.worst_predicate=mask;
        }
    }
    return result;
}

Plan::Plan(const Sequence& order,const Difference delta) noexcept :
    count_(order.size),difference_(delta) {
    for (Count i=0;i<order.size;++i) ranks_[order.sites[i].index]=i;
}

Count Plan::rank(const Site site) const noexcept {
    if (site.index>=count_) return count_;
    return ranks_[site.index];
}

Decision Plan::screen(const Graph& graph,const Sequence& baseline,const Sequence& candidate) noexcept {
    const Comparison check=compare(graph,baseline,candidate);
    if (const Failure* f=std::get_if<Failure>(&check)) return *f;
    const Difference& d=std::get<Difference>(check);
    if (d.worst.finish>0 || d.worst.predicate>0) return Failure::regression;
    if (d.proposal.finish==d.baseline.finish && d.proposal.predicate==d.baseline.predicate)
        return Failure::unchanged;
    return Plan{candidate,d};
}

Workspace::Workspace() {
    tape_.code.reserve(extent);
}

Proposal Workspace::suggest(const Graph& graph,const Goal goal) {
    if (!valid(graph) || goal>Goal::predicate) return Failure::shape;
    tape_.code.clear();
    stx_priroda::dispatch::Interface boundary{};
    const bool fixed=goal==Goal::ordinary;
    const bool promote=goal==Goal::predicate;
    Count horizon=0;
    for (Count i=0;i<graph.size;++i) {
        const Operation& op=graph.nodes[i];
        const Count price=fixed?op.time.usual:op.time.high;
        horizon+=price;
        const Kind kind=proxy(op.kind);
        const Bank bank=kind==Kind::compute?Bank::none:Bank::integer;
        tape_.code.push_back(stx_priroda::Operation{kind,bank,0U,price});
        boundary.predecessors[i]=op.prior;
        boundary.demand[i]=op.demand;
    }
    // A production date for the predicate matters even when it is not
    // on the longest path to block completion. Use this region's own
    // serial charge as an end demand. The comparison never charges it.
    if (promote) {
        for (Mask m=graph.predicate;m;m&=m-1U) {
            const Count i=static_cast<Count>(std::countr_zero(m));
            boundary.demand[i]+=horizon;
        }
    }
    const stx_priroda::dispatch::Validation v=dispatch_.prepare_scope(tape_,boundary);
    if (!std::holds_alternative<std::monostate>(v)) return Failure::refusal;
    const stx_priroda::dispatch::Result issued=dispatch_.schedule(graph.architecture,
        stx_priroda::dispatch::Policy::slack);
    const stx_priroda::dispatch::Order* p=std::get_if<stx_priroda::dispatch::Order>(&issued);
    if (p==nullptr) return Failure::refusal;
    const Sequence sequence{(*p).sites,(*p).length};
    if (!legal(graph,sequence)) return Failure::edge;
    return sequence;
}

Decision Workspace::advise(const Graph& graph) {
    const Goal goal=graph.predicate?Goal::predicate:Goal::spread;
    const Proposal proposal=suggest(graph,goal);
    if (const Failure* failure=std::get_if<Failure>(&proposal)) return *failure;
    const Sequence& order=std::get<Sequence>(proposal);
    const Sequence input=original(graph.size);
    Count different=0U;
    for (Count k=0U;k<graph.size;++k) different|=order.sites[k].index^k;
    if (!different) return Failure::unchanged;

    // The quiet path can omit all latency supports if a nominal
    // improvement is impossible for the proposed order.
    const Price first=nominal(graph,input);
    const Price second=nominal(graph,order);
    const Clock* a=std::get_if<Clock>(&first);
    const Clock* b=std::get_if<Clock>(&second);
    if (!a || !b) return Failure::edge;
    if ((*b).finish>(*a).finish || (*b).predicate>(*a).predicate) return Failure::regression;
    if ((*a).finish==(*b).finish && (*a).predicate==(*b).predicate) return Failure::unchanged;
    return Plan::screen(graph,input,order);
}

namespace {
// This index deliberately ignores service duration and boundary dates.
// Even two graphs with identical precedence and different timing cannot
// produce a hit without the exact comparison that follows.
[[nodiscard]] Count index_word(const Graph& graph) noexcept {
    Count word=graph.size^(graph.predicate*31U);
    for (Count i=0;i<graph.size;++i) {
        const Operation& op=graph.nodes[i];
        const Count service=static_cast<Count>(op.kind);
        const Count item=op.prior*33U+op.wait*13U+service;
        word=std::rotl(word,5)^item;
    }
    const Count result=word^(word>>7U)^(word>>14U)^(word>>21U)^(word>>28U);
    return result;
}

[[nodiscard]] bool same(const Graph& a,const Graph& b) noexcept {
    if (a.size!=b.size || a.architecture!=b.architecture || a.predicate!=b.predicate)
        return false;
    Count difference=0U;
    for (Count i=0;i<a.size;++i) {
        const Operation& x=a.nodes[i];
        const Operation& y=b.nodes[i];
        difference|=x.prior^y.prior;
        difference|=x.wait^y.wait;
        difference|=static_cast<Count>(x.kind)^static_cast<Count>(y.kind);
        difference|=x.time.low^y.time.low;
        difference|=x.time.usual^y.time.usual;
        difference|=x.time.high^y.time.high;
        difference|=x.release^y.release;
        difference|=x.demand^y.demand;
    }
    const bool equal=difference==0U;
    return equal;
}
} // namespace

RankTable::RankTable() : slots_(capacity) {
    static_assert(std::has_single_bit(capacity));
}

Decision RankTable::advise(const Graph& graph,Workspace& workspace) {
    if (!valid(graph)) return Failure::shape;
    if (slots_.empty()) return workspace.advise(graph);
    ++counts_.queries;
    const Count key=index_word(graph)&(capacity-1U);
    Entry& slot=slots_[key];
    if (same(graph,slot.graph)) {
        ++counts_.hits;
        return slot.decision;
    }
    const Decision result=workspace.advise(graph);
    counts_.evictions+=static_cast<std::uint64_t>(slot.graph.size!=0U);
    slot.graph.size=graph.size;
    slot.graph.architecture=graph.architecture;
    slot.graph.predicate=graph.predicate;
    std::copy_n(graph.nodes.begin(),graph.size,slot.graph.nodes.begin());
    slot.decision=result;
    return result;
}
} // namespace stx_machine
