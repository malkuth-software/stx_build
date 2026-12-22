#include "cases.hpp"
#include <algorithm>
#include <bit>
#include <stdexcept>

namespace shuffle_study {
namespace {
[[nodiscard]] bool heavy(const Kind kind) noexcept {
    const bool result=kind==Kind::multiply || kind==Kind::divide;
    return result;
}

[[nodiscard]] Count start(const Tape& tape,const Count site) noexcept {
    if (site==0U) return 0U;
    return tape.code[site-1U].inputs_end;
}

[[nodiscard]] Count demand(const Count bits,const Count cap) noexcept {
    const Count count=static_cast<Count>(std::popcount(bits));
    if (count==0U) return 0U;
    const Count extra=(count-1U)/cap;
    return extra;
}
}

// Independent precedence and launch-capacity certificate. Every member
// of a set with tail >= Q has to start by T-Q. At least one of m starts
// on a c-wide resource must be at tick floor((m-1)/c) or later.
Count lower(const Graph& graph,const Architecture arch) {
    const Budget machine=budget(arch);
    std::array<Count,width+input_limit> required{};
    Count reads=0;
    Count expensive=0;
    for (Count end=graph.count;end>0U;--end) {
        const Count i=end-1U;
        const Task& task=graph.nodes[i];
        const Count length=required[graph.inputs+i]+task.duration;
        required[graph.inputs+i]=length;
        required[task.a]=std::max(required[task.a],length);
        if (task.b!=none) required[task.b]=std::max(required[task.b],length);
        reads|=static_cast<Count>(task.kind==Kind::load)<<i;
        expensive|=static_cast<Count>(heavy(task.kind))<<i;
    }
    Count bound=0;
    for (Count i=0;i<graph.count;++i) {
        const Count time=required[graph.inputs+i];
        Count group=0;
        for (Count j=0;j<graph.count;++j)
            group|=static_cast<Count>(required[graph.inputs+j]>=time)<<j;
        const Count all=demand(group,machine.issue);
        const Count loads=demand(group&reads,machine.memory);
        const Count arithmetic=demand(group&expensive,1);
        const Count limit=std::max({all,loads,arithmetic});
        bound=std::max(bound,time+limit);
    }
    return bound;
}

Order natural(const Count n) {
    Order result{};
    if (n>width) throw std::length_error("order extent");
    result.length=n;
    for (Count i=0;i<n;++i) result.sites[i]=Site{i};
    return result;
}

// The audit is outside all timing intervals. Reproduce the clock using
// histories of start dates and count live values from interval endpoints.
// The generated scenes have integer results, no constant or ordered effects,
// two operands at most and one final export.
Cost replay(const Tape& input,const Order& order,const Architecture arch) {
    const Count n=order.length;
    const Count args=static_cast<Count>(input.parameters.size());
    if (n==0U || n!=input.code.size() || n>width || args>input_limit || input.exports.size()!=1U)
        throw std::logic_error("unexpected audit extent");
    const Budget limits=budget(arch);
    std::array<Count,width+input_limit> complete{};
    std::array<Count,width+input_limit> last{};
    std::array<Count,width> start_date{};
    std::array<Count,width> loads{};
    std::array<Count,width+2U> drops{};
    Count issued_loads=0;
    Count next_heavy=0;
    Count now=0;
    Count finish=0;
    for (Count k=0;k<n;++k) {
        const Count i=order.sites[k].index;
        if (i>=n || complete[args+i]) throw std::logic_error("not a permutation");
        const Operation& item=input.code[i];
        if (k>=limits.issue) now=std::max(now,start_date[k-limits.issue]+1U);
        if (item.kind==Kind::load && issued_loads>=limits.memory)
            now=std::max(now,loads[issued_loads-limits.memory]+1U);
        if (heavy(item.kind)) now=std::max(now,next_heavy);
        for (Count j=start(input,i);j<item.inputs_end;++j) {
            const Count id=input.operands[j].id;
            if (id>=args+n || (id>=args && !complete[id])) throw std::logic_error("premature read");
            now=std::max(now,complete[id]);
            last[id]=k+1U;
        }
        if (item.kind==Kind::load) {
            loads[issued_loads]=now;
            ++issued_loads;
        }
        if (heavy(item.kind)) next_heavy=now+1U;
        start_date[k]=now;
        complete[args+i]=now+static_cast<Count>(item.charge);
        finish=std::max(finish,complete[args+i]);
    }
    last.at(input.exports.front().id)=n+1U;
    for (Count i=0;i<args+n;++i) {
        if (last[i]==0U) throw std::logic_error("unused result");
        ++drops[last[i]];
    }
    Count live=args;
    Count peak=args;
    for (Count i=1;i<=n;++i) {
        if (live<drops[i]) throw std::logic_error("invalid lifetime");
        live=live-drops[i]+1U;
        peak=std::max(peak,live);
    }
    if (live!=1U) throw std::logic_error("missing output");
    return Cost{finish,peak};
}

void materialize(const Tape& input,const Order& order,Tape& output) {
    if (&input==&output || order.length>width || order.length!=input.code.size() ||
        input.parameters.size()>input_limit) throw std::invalid_argument("invalid rewrite");
    const Count args=static_cast<Count>(input.parameters.size());
    std::array<Value,width+input_limit> values{};
    values.fill(constant);
    for (Count i=0;i<args;++i) values[i]=Value{i};
    output.parameters=input.parameters;
    output.code.clear();
    output.operands.clear();
    output.exports.clear();
    for (Count k=0;k<order.length;++k) {
        const Count i=order.sites[k].index;
        if (i>=order.length || values[args+i].id!=constant.id) throw std::logic_error("repeated operation");
        const Operation& op=input.code[i];
        const Count first=start(input,i);
        std::array<Value,2> operands{};
        for (Count q=first;q<op.inputs_end;++q) {
            const Value src=values.at(input.operands.at(q).id);
            if (src.id==constant.id) throw std::logic_error("invalid order");
            operands.at(q-first)=src;
        }
        const std::span<const Value> used(operands.data(),op.inputs_end-first);
        values[args+i]=output.append(op.kind,op.bank,op.charge,used);
    }
    for (const Value id : input.exports) output.exports.push_back(values.at(id.id));
}

void independent_check(const Tape& input,const Order& result,const Architecture arch) {
    Tape changed{};
    materialize(input,result,changed);
    const Encoder engine(changed,arch);
    const Summary summary=engine.summary();
    if (result.finish!=summary.finish || result.peak.integer!=summary.peak.integer ||
        result.peak.vector!=summary.peak.vector || result.peak.unresolved!=summary.peak.unresolved)
        throw std::logic_error("Priroda and dispatch disagree");
}
} // namespace shuffle_study
