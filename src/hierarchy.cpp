#include "regions.hpp"
#include <stx_priroda/stalls.hpp>

#include <algorithm>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

namespace stx_priroda::hierarchy {
namespace detail {
namespace {
[[nodiscard]] Count& column(Pressure& state,const Bank type) {
    switch (type) {
    case Bank::integer: return state.integer;
    case Bank::vector: return state.vector;
    case Bank::unknown: return state.unresolved;
    default: throw std::logic_error("missing storage class");
    }
}
}

void increment(Pressure& state,const Bank type) {
    if (type==Bank::none) return;
    Count& count=column(state,type);
    if (count==std::numeric_limits<Count>::max()) throw std::overflow_error("live count");
    ++count;
}

void decrement(Pressure& state,const Bank type) {
    if (type==Bank::none) return;
    Count& count=column(state,type);
    if (!count) throw std::logic_error("storage underflow");
    --count;
}

Pressure add(const Pressure a,const Pressure b) {
    constexpr Count max=std::numeric_limits<Count>::max();
    if (a.integer>max-b.integer || a.vector>max-b.vector || a.unresolved>max-b.unresolved)
        throw std::overflow_error("nested live count");
    return Pressure{a.integer+b.integer,a.vector+b.vector,a.unresolved+b.unresolved};
}

Pressure peak(const Pressure a,const Pressure b) noexcept {
    return Pressure{std::max(a.integer,b.integer),std::max(a.vector,b.vector),
                    std::max(a.unresolved,b.unresolved)};
}
}

namespace {
using detail::Layout;
using detail::Phase;

// For one bank, resident capacity is K. A child's unbacked peak P
// leaves max(0,K-P) slots available to the parent. Preserve any excess
// once at this boundary. Paying for it deeper cannot save more slots.
[[nodiscard]] Count transfers(const Count carry,const Count child,const Count limit) noexcept {
    const Count room=limit-std::min(limit,child);
    const Count count=carry-std::min(room,carry);
    return count;
}

void accumulate(Tick& total,const Tick inherited,const Count here) {
    const Tick available=std::numeric_limits<Tick>::max()-total;
    if (available<inherited || available-inherited<here)
        throw std::overflow_error("frame count");
    total+=inherited;
    total+=here;
}

[[nodiscard]] Price measure(const Tape& tape,const Encoder& model,const std::span<const Binding> calls,
                            const std::vector<Record>& children,const bool prior,const Budget limits) {
    const Summary summary=model.summary();
    Price result{summary.finish,summary.peak,Frames{summary.peak}};
    if (calls.empty()) return result;
    const Count args=static_cast<Count>(tape.parameters.size());
    std::vector<unsigned char> used(tape.code.size(),0U);
    for (const Value v : tape.operands) {
        if (v.id!=constant.id && v.id>=args) used[v.id-args]=1U;
    }
    for (const Value v : tape.exports) {
        if (v.id>=args) used[v.id-args]=1U;
    }
    for (const Binding binding : calls) {
        const Count i=binding.call.index;
        Pressure carried=model.live(Gap{i+1U});
        // The returned value does not yet exist inside the child. Arguments
        // with future uses retain a parent slot for the entire invocation.
        if (used[i]) detail::decrement(carried,tape.code[i].bank);
        const Record& callee=children.at(binding.callee.index);
        const Price& p=prior?callee.original:callee.selected;
        result.peak=detail::peak(result.peak,detail::add(carried,p.peak));
        result.frames.local_peak=detail::peak(result.frames.local_peak,p.frames.local_peak);
        const Count integers=transfers(carried.integer,p.peak.integer,limits.integer_values);
        const Count vectors=transfers(carried.vector,p.peak.vector,limits.vector_values);
        accumulate(result.frames.integer_pairs,p.frames.integer_pairs,integers);
        accumulate(result.frames.vector_pairs,p.frames.vector_pairs,vectors);
    }
    return result;
}

[[nodiscard]] bool accept(const Price& before,const Price& after,const Budget model,const Storage storage) noexcept {
    const bool save=storage==Storage::save_across_calls;
    const Pressure needed=save?after.frames.local_peak:after.peak;
    if (needed.unresolved || needed.integer>model.integer_values || needed.vector>model.vector_values)
        return false;
    if (save && (after.frames.integer_pairs>before.frames.integer_pairs ||
                 after.frames.vector_pairs>before.frames.vector_pairs)) return false;
    if (after.elapsed>before.elapsed || after.peak.integer>before.peak.integer ||
        after.peak.vector>before.peak.vector) return false;
    const bool better=after.elapsed<before.elapsed || after.peak.integer<before.peak.integer ||
                      after.peak.vector<before.peak.vector;
    const bool less=save && (after.frames.integer_pairs<before.frames.integer_pairs ||
                             after.frames.vector_pairs<before.frames.vector_pairs);
    return better || less;
}

struct Plan {
    const Program& source;
    Solution& result;
    Architecture arch;
    Budget limits;
    Storage storage{};
    Depth depth{};
    std::vector<detail::Placement>& inverse;
    stalls::Planner& planner;
};

// Reuse the source model until a phase actually changes its prices or
// order. Then retain the successful expanded replay for the next level.
struct Pricing {
    const Encoder& original;
    std::optional<Encoder> revised{};
};

// The strand level follows rule 2 of the project design, where registers
// inside the budget are free. The older levels keep their stricter test.
[[nodiscard]] bool approve(const Price& before,const Price& after,const Plan& plan) {
    const bool save=plan.storage==Storage::save_across_calls;
    if (save && (after.frames.integer_pairs>before.frames.integer_pairs ||
                 after.frames.vector_pairs>before.frames.vector_pairs)) return false;
    const Claim old{Bound::exact(before.elapsed),save?before.frames.local_peak:before.peak,before.elapsed};
    const Claim now{Bound::exact(after.elapsed),save?after.frames.local_peak:after.peak,after.elapsed};
    return improves(old,now,plan.limits);
}

// Replay a proposed layout in full and keep it only if it improves.
void adopt(const Plan& plan,const bool strand,Layout& alternative,Layout& current,Pricing& models,
           Price& price,Level& counters) {
    Encoder expanded(alternative.tape,plan.arch);
    const Price candidate=measure(alternative.tape,expanded,alternative.links,plan.result.records,false,plan.limits);
    const bool better=strand?approve(price,candidate,plan):accept(price,candidate,plan.limits,plan.storage);
    if (!better) return;
    models.revised=std::move(expanded);
    current=std::move(alternative);
    price=candidate;
    counters.committed=counters.reordered;
}

void attempt(const Plan& plan,const Phase phase,Layout& current,Pricing& models,
             Price& price,Level& counters) {
    Layout alternative{};
    const Encoder& initial=models.revised?*models.revised:models.original;
    detail::propose(current,initial,plan.arch,phase,counters,alternative);
    if (!counters.reordered) return;
    adopt(plan,false,alternative,current,models,price,counters);
}

// Order whole windows by strands. Calls and other drains bound them.
void strands(const Plan& plan,Layout& current,Pricing& models,Price& price,Level& counters) {
    const Encoder& initial=models.revised?*models.revised:models.original;
    const stalls::Audit before=plan.planner.audit();
    const std::vector<Site> order=stalls::plan(current.tape,initial,plan.arch,{},stalls::Grain::automatic,plan.planner);
    const stalls::Audit& after=plan.planner.audit();
    counters.proposed=after.windows-before.windows;
    counters.blocked=after.refused-before.refused;
    counters.reordered=after.by_site+after.by_block-before.by_site-before.by_block;
    if (order.empty()) return;
    Layout alternative{};
    detail::apply(current,order,alternative);
    const Encoder next(alternative.tape,plan.arch);
    // Relief is for the published budgets. On the line, excess is charged.
    const bool unreal=!on_line(plan.limits) && !fits(initial.summary().peak,plan.limits) &&
                      fits(next.summary().peak,plan.limits);
    if (!unreal && stalls::exits_later(current.tape,initial,next,order)) return;
    adopt(plan,true,alternative,current,models,price,counters);
}

// Every call drains the clock, so work here and each call add.
[[nodiscard]] Bound inherited(const Record& record,const Work& local,const std::span<const Binding> links,
                              const std::vector<Record>& children) {
    const Tick own=record.selected.elapsed-record.child_after;
    Bound total=local.unknown_calls?Bound::at_least(own):Bound::exact(own);
    for (const Binding link : links) total=across_drain(total,children.at(link.callee.index).cost);
    return total;
}

[[nodiscard]] Tick waits(const Summary& cost) noexcept {
    const Tick delay=cost.exposed_wait+cost.terminal_wait;
    return delay;
}

void visit(const Plan& plan,const Function id,const std::span<const Hint> hints) {
    const Tape& original=plan.source.trace(id);
    const std::span<const Binding> links=plan.source.bindings(id);
    const Encoder& initial=plan.source.body(id);
    Record record{};
    record.original=measure(original,initial,links,plan.result.records,true,plan.limits);
    record.minimum=detail::bound(plan.source,id,plan.result.records);
    record.opaque=plan.source.cost(id).expanded.unknown_calls;
    record.waits_before=waits(initial.summary());
    record.depth=1U;
    record.read_only=true;
    Layout layout{};
    layout.tape=original;
    layout.links.assign(links.begin(),links.end());
    if (!hints.empty()) {
        layout.estimates.resize(original.code.size(),0U);
        for (const Hint& h : hints) {
            const Count k=h.call.index;
            if (k>=original.code.size() || original.code[k].kind!=Kind::external_call ||
                !h.delay || h.delay>dispatch::maximum_delay || layout.estimates[k])
                throw std::invalid_argument("invalid external call estimate");
            layout.estimates[k]=h.delay;
            ++record.guided;
        }
    }
    for (const Binding link : links) {
        const Record& child=plan.result.records.at(link.callee.index);
        Operation& op=layout.tape.code[link.call.index];
        if (op.kind==Kind::call && !child.read_only) {
            // Tighten only the planning permission. The callee identity
            // and operation kind in the actual program must not change.
            op.kind=Kind::ordered_call;
            ++record.tightened_calls;
        }
        // Only the strand level may choose a slower body, to make it fit.
        if (op.charge<child.original.elapsed ||
            (plan.depth==Depth::islands && child.selected.elapsed>child.original.elapsed))
            throw std::logic_error("bad child price");
        op.charge-=child.original.elapsed;
        op.charge+=child.selected.elapsed;
        record.child_before+=child.original.elapsed;
        record.child_after+=child.selected.elapsed;
        record.depth=std::max(record.depth,child.depth+1U);
        record.waits_before+=child.waits_before;
        record.waits_after+=child.waits_after;
    }
    Price price=record.original;
    Pricing models{initial};
    if (!links.empty()) {
        if (record.child_before!=record.child_after) models.revised.emplace(layout.tape,plan.arch);
        const Encoder& inherited=models.revised?*models.revised:initial;
        price=measure(layout.tape,inherited,layout.links,plan.result.records,false,plan.limits);
        if (price.elapsed!=record.original.elapsed-record.child_before+record.child_after)
            throw std::logic_error("non-additive drain");
    }
    record.inherited=price;
    const Count n=static_cast<Count>(original.code.size());
    Count movable=0;
    Count calls=0;
    for (const Operation& op : layout.tape.code) {
        movable+=static_cast<Count>(detail::movable(op.kind));
        calls+=static_cast<Count>(detail::call(op.kind));
        record.read_only&=detail::arithmetic(op.kind) || op.kind==Kind::divide ||
                          op.kind==Kind::load || op.kind==Kind::call;
    }
    if (movable>1U) {
        layout.positions.resize(n);
        for (Count i=0;i<n;++i) layout.positions[i]=Site{i};
        attempt(plan,Phase::leaf,layout,models,price,record.leaves);
        record.micro=price;
        attempt(plan,Phase::group,layout,models,price,record.groups);
        record.regions=price;
        if (plan.depth==Depth::strands) strands(plan,layout,models,price,record.stalls);
        record.strands=price;
        if (calls) attempt(plan,Phase::invocation,layout,models,price,record.calls);
        if (record.leaves.committed || record.groups.committed || record.stalls.committed ||
            record.calls.committed) {
            for (Count i=0;i<n;++i) {
                if (layout.positions[i].index!=i && detail::call(layout.tape.code[i].kind))
                    ++record.call_moves;
            }
            record.order=std::move(layout.positions);
        }
    } else {
        record.micro=price;
        record.regions=price;
        record.strands=price;
    }
    record.selected=price;
    record.cost=inherited(record,initial.summary().work,links,plan.result.records);
    if (price.elapsed<record.minimum.elapsed || price.peak.integer<record.minimum.peak.integer ||
        price.peak.vector<record.minimum.peak.vector || price.peak.unresolved<record.minimum.peak.unresolved)
        throw std::logic_error("violated a compositional lower bound");

    // Program::add expects unexpanded call overhead and applies each bound
    // price once. This also revalidates every remapped ABI at the boundary.
    for (const Binding b : layout.links) {
        const Tick child=plan.result.records[b.callee.index].selected.elapsed;
        layout.tape.code[b.call.index].charge-=child;
        const Count position=b.call.index;
        const Count origin=record.order.empty()?position:record.order.at(position).index;
        if (original.code.at(origin).kind==Kind::call && !plan.result.records[b.callee.index].read_only)
            layout.tape.code[position].kind=Kind::call;
    }
    const Contract contract=plan.source.contract(id);
    const Function actual=plan.result.program.add(contract,std::move(layout.tape),layout.links);
    const FunctionCost saved=plan.result.program.cost(actual);
    if (actual.index!=id.index || saved.local.finish!=price.elapsed ||
        saved.expanded.unknown_calls!=record.opaque || saved.invocations!=plan.source.cost(id).invocations)
        throw std::logic_error("changed function contract");
    record.waits_after+=waits(saved.local);
    plan.result.records.push_back(std::move(record));
    detail::validate(plan.source,plan.result,id,plan.inverse);
}
}

Solution solve(const Program& source,const std::span<const Hint> hints,const Storage storage,
               const Depth depth) {
    if (storage!=Storage::resident && storage!=Storage::save_across_calls)
        throw std::invalid_argument("invalid storage policy");
    if (depth>Depth::strands) throw std::invalid_argument("invalid depth");
    const Architecture arch=source.architecture();
    Solution answer(arch);
    std::vector<detail::Placement> inverse{};
    stalls::Planner planner{};
    const Plan plan{source,answer,arch,budget(arch),storage,depth,inverse,planner};
    const Count n=source.size();
    answer.records.reserve(n);
    std::size_t cursor=0;
    for (Count id=0;id<n;++id) {
        const std::size_t first=cursor;
        while (cursor<hints.size() && hints[cursor].function.index==id) ++cursor;
        visit(plan,Function{id},hints.subspan(first,cursor-first));
    }
    if (cursor!=hints.size()) throw std::invalid_argument("unsorted or unbound estimates");
    return answer;
}
} // namespace stx_priroda::hierarchy
