#include "regions.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace stx_priroda::hierarchy {
namespace {
struct Frame {
    Function id{};
    Count site{};
    Count edge{};
    std::vector<Tick> ready{};
    std::vector<Count> uses{};
};

// Independent event replay. No micro or parent scheduler is called here.
struct Clock {
    Budget budget{};
    Tick now{};
    Tick finish{};
    Tick overhead{};
    Tick gate{};
    Tick store{};
    Tick memory{};
    Count starts{};
    Count loads{};
    Count heavy{};

    void reset(const Tick cost) {
        if (cost>std::numeric_limits<Tick>::max()-finish) throw std::overflow_error("elapsed");
        finish+=cost;
        overhead+=cost;
        now=finish;
        gate=finish;
        store=finish;
        memory=finish;
        starts=0U;
        loads=0U;
        heavy=0U;
    }
    [[nodiscard]] Tick event(const Operation& op,Tick arrival) {
        const bool service=op.kind!=Kind::marker;
        const bool access=op.kind==Kind::load || op.kind==Kind::store;
        const bool expensive=op.kind==Kind::multiply || op.kind==Kind::divide;
        arrival=std::max({arrival,now,gate});
        if (access) arrival=std::max(arrival,store);
        if (op.kind==Kind::store) arrival=std::max(arrival,memory);
        if (arrival==now && ((service && starts==budget.issue) ||
            (access && loads==budget.memory) || (expensive && heavy!=0U))) ++arrival;
        if (arrival!=now) {
            now=arrival;
            starts=0U;
            loads=0U;
            heavy=0U;
        }
        starts+=static_cast<Count>(service);
        loads+=static_cast<Count>(access);
        heavy+=static_cast<Count>(expensive);
        const Tick date=now+op.charge;
        if (op.kind==Kind::branch) gate=date;
        if (op.kind==Kind::store) store=date;
        if (access) memory=std::max(memory,date);
        finish=std::max(finish,date);
        return date;
    }
};

struct Walk {
    const Program& program;
    Tick limit{};
    Clock clock{};
    Pressure live{};
    Expansion result{};
    std::vector<Frame> frames{};

    void enter(const Function id) {
        const Tape& tape=program.trace(id);
        if (result.invocations>=limit || tape.code.size()>limit-result.operations)
            throw std::length_error("invocation expansion limit");
        ++result.invocations;
        result.operations+=tape.code.size();
        Frame next{};
        next.id=id;
        const std::size_t extent=tape.parameters.size()+tape.code.size();
        next.ready.resize(extent,clock.now);
        next.uses.assign(extent,0U);
        for (const Value v : tape.operands) {
            if (v.id!=constant.id) ++next.uses[v.id];
        }
        for (const Value v : tape.exports) ++next.uses[v.id];
        for (Count j=0;j<tape.parameters.size();++j) {
            if (next.uses[j]) detail::increment(live,tape.parameters[j]);
        }
        result.peak=detail::peak(result.peak,live);
        frames.push_back(std::move(next));
    }

    void produce(Frame& f,const Tick time) {
        const Tape& tape=program.trace(f.id);
        const Count output=static_cast<Count>(tape.parameters.size())+f.site;
        f.ready[output]=time;
        if (f.uses[output]) detail::increment(live,tape.code[f.site].bank);
        result.peak=detail::peak(result.peak,live);
        ++f.site;
    }

    void step() {
        Frame& f=frames.back();
        const Tape& tape=program.trace(f.id);
        const Count i=f.site;
        if (i==tape.code.size()) {
            for (const Value v : tape.exports) detail::decrement(live,detail::bank(tape,v.id));
            frames.pop_back();
            if (!frames.empty()) {
                clock.reset(0U);
                produce(frames.back(),clock.finish);
            }
            return;
        }
        const Operation& op=tape.code[i];
        Tick available=0;
        for (Count j=detail::begin(tape,i);j<op.inputs_end;++j) {
            const Count v=tape.operands[j].id;
            if (v==constant.id) continue;
            available=std::max(available,f.ready[v]);
            if (f.uses[v]==0U) throw std::logic_error("missing value");
            --f.uses[v];
            if (!f.uses[v]) detail::decrement(live,detail::bank(tape,v));
        }
        const std::span<const Binding> edges=program.bindings(f.id);
        if (f.edge<edges.size() && edges[f.edge].call.index==i) {
            const Function child=edges[f.edge].callee;
            ++f.edge;
            const Tick charge=program.cost(child).local.finish;
            if (op.charge<charge) throw std::logic_error("invalid bound charge");
            clock.reset(op.charge-charge);
            enter(child);
            return;
        }
        if (detail::drain(op.kind)) {
            clock.reset(op.charge);
            produce(f,clock.finish);
        } else {
            const Tick finish=clock.event(op,available);
            produce(f,finish);
        }
    }
};
}

Expansion expand(const Program& source,const Function root,const Tick operation_limit) {
    if (!operation_limit || source.cost(root).invocations>operation_limit)
        throw std::length_error("invocation expansion limit");
    Walk scan{source,operation_limit,Clock{budget(source.architecture())}};
    scan.enter(root);
    while (!scan.frames.empty()) scan.step();
    if (scan.live.integer || scan.live.vector || scan.live.unresolved)
        throw std::logic_error("dangling live value");
    scan.result.finish=scan.clock.finish;
    scan.result.waits=scan.clock.finish-scan.clock.overhead;
    return scan.result;
}
} // namespace stx_priroda::hierarchy
