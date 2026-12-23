#include <stx_priroda/stalls.hpp>
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace stx_priroda::stalls {
namespace {
constexpr Count none=std::numeric_limits<Count>::max();

[[nodiscard]] Count begin(const Tape& tape,const Count i) noexcept {
    if (!i) return 0U;
    return tape.code[i-1U].inputs_end;
}

[[nodiscard]] bool drain(const Kind kind) noexcept {
    const bool result=kind==Kind::call || kind==Kind::fixed_call || kind==Kind::opaque ||
                      kind==Kind::cut || kind==Kind::ordered_call || kind==Kind::external_call;
    return result;
}

[[nodiscard]] dispatch::Lane lane(const Kind kind) noexcept {
    if (kind==Kind::load || kind==Kind::store) return dispatch::Lane::memory;
    if (kind==Kind::multiply || kind==Kind::divide) return dispatch::Lane::product;
    return dispatch::Lane::ordinary;
}

void withdraw(Pressure& count,const Bank bank) {
    Count* column=nullptr;
    if (bank==Bank::integer) column=&count.integer;
    if (bank==Bank::vector) column=&count.vector;
    if (bank==Bank::unknown) column=&count.unresolved;
    if (column==nullptr) return;
    if (!*column) throw std::logic_error("window storage underflow");
    --*column;
}

[[nodiscard]] Tape stretched(const Tape& tape,const Architecture architecture,
                             const std::span<const Bound> services) {
    Tape result=tape;
    const Tick unknown=probe(tape,architecture,services);
    for (Count i=0U;i<result.code.size();++i) {
        const std::optional<Tick> highest=services[i].upper();
        result.code[i].charge=highest?*highest:services[i].lower()+unknown;
    }
    return result;
}

[[nodiscard]] Claim quote(const Tape& tape,const Encoder& model,const Architecture architecture,
                          const std::span<const Bound> services) {
    const Summary summary=model.summary();
    bool bounded=summary.work.unknown_calls==0U;
    Tick stretch=summary.finish;
    if (!services.empty()) {
        for (const Bound& service : services) bounded&=service.bounded();
        const Encoder slow(stretched(tape,architecture,services),architecture);
        stretch=slow.summary().finish;
    }
    const Claim result=Claim{bounded?Bound::within(summary.finish,stretch-summary.finish):Bound::at_least(summary.finish),
                       summary.peak,stretch};
    return result;
}
} // namespace

bool fence(const Kind kind) noexcept {
    const bool result=drain(kind) || kind==Kind::branch || kind==Kind::marker;
    return result;
}

Tick probe(const Tape& tape,const Architecture architecture,const std::span<const Bound> services) {
    Tick longest=1U;
    for (Count i=0U;i<tape.code.size();++i) {
        if (fence(tape.code[i].kind)) continue;
        const std::optional<Tick> highest=services.empty()?std::nullopt:services[i].upper();
        longest=std::max(longest,highest?*highest:tape.code[i].charge);
    }
    const Tick result=std::min<Tick>(longest,horizon)*budget(architecture).integer_values;
    return result;
}

Claim price(const Tape& tape,const Architecture architecture,const std::span<const Bound> services) {
    const Encoder model(tape,architecture);
    return quote(tape,model,architecture,services);
}

Extract::Extract(const Tape& tape,const Encoder& baseline,const Architecture architecture,
                 const std::span<const Bound> services) :
    tape_(tape),baseline_(baseline),architecture_(architecture),services_(services),
    unknown_(probe(tape,architecture,services)) {
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count n=static_cast<Count>(tape.code.size());
    if (!services.empty()) {
        if (services.size()!=n) throw std::invalid_argument("one service bound per site");
        for (Count i=0U;i<n;++i)
            if (services[i].lower()!=tape.code[i].charge) throw std::invalid_argument("service bound");
        slow_.emplace(stretched(tape,architecture,services),architecture);
    }
    last_.assign(args+n,0U);
    demand_.assign(args+n,0U);
    names_.assign(args+n,none);
    for (const Value v : tape.exports) last_[v.id]=n+1U;
    // A drain waits for everything before it, so no demand crosses one. The
    // demand sets priorities only and saturates.
    Count floor=n;
    std::vector<Count> piece(n,0U);
    for (Count end=n;end>0U;--end) {
        const Count i=end-1U;
        if (drain(tape.code[i].kind)) floor=i;
        piece[i]=floor;
    }
    for (Count end=n;end>0U;--end) {
        const Count i=end-1U;
        const Operation& op=tape.code[i];
        const Tick below=op.charge+demand_[args+i];
        const Count chain=static_cast<Count>(std::min<Tick>(below,horizon/2U));
        for (Count k=begin(tape,i);k<op.inputs_end;++k) {
            const Count id=tape.operands[k].id;
            if (id==constant.id) continue;
            last_[id]=std::max(last_[id],end);
            if (id<args || drain(op.kind) || piece[id-args]!=piece[i]) continue;
            demand_[id]=std::max(demand_[id],chain);
        }
    }
}

Graph Extract::graph(const Count first,const Count end) & {
    if (first>=end || end>tape_.code.size()) throw std::out_of_range("window");
    const Count args=static_cast<Count>(tape_.parameters.size());
    const Count n=end-first;
    const Count own=args+first;
    rows_.clear();
    edges_.clear();
    live_in_.clear();
    live_out_.clear();
    outside_.clear();
    since_.clear();
    const bool drained=end==tape_.code.size() || drain(tape_.code[end].kind);
    Count exits=0U;
    Count store=none;
    for (Count i=0U;i<n;++i) {
        const Count at=first+i;
        const Operation& op=tape_.code[at];
        if (fence(op.kind)) throw std::invalid_argument("fence inside a window");
        // Longer services than the clock can hold are refused with it.
        Row row{lane(op.kind),Flow::plain,op.bank,false,
                static_cast<Count>(std::min(op.charge,horizon)),0U};
        if (!services_.empty()) {
            const std::optional<Tick> highest=services_[at].upper();
            row.endless=!highest;
            if (highest) row.padding=static_cast<Count>(std::min(*highest-op.charge,horizon));
        }
        rows_.push_back(row);
        const Site reader{i};
        for (Count k=begin(tape_,at);k<op.inputs_end;++k) {
            const Count id=tape_.operands[k].id;
            if (id==constant.id) continue;
            Count value=id-own;
            if (id<own) {
                Count& name=names_[id];
                if (name==none) {
                    name=n+static_cast<Count>(outside_.size());
                    outside_.push_back(id);
                }
                value=name;
            }
            edges_.push_back(Edge{value,reader,true});
        }
        if (op.kind==Kind::load || op.kind==Kind::store) {
            if (store!=none) edges_.push_back(Edge{store,reader,false});
            if (op.kind==Kind::store) {
                for (const Count load : since_) edges_.push_back(Edge{load,reader,false});
                since_.clear();
                store=i;
            } else since_.push_back(i);
        }
        if (last_[args+at]<=end) continue;
        // Paths beyond an open end may each want a different value, so each
        // is an exit of its own.
        live_out_.push_back(LiveOut{i,drained?no_exit:exits,demand_[args+at],true});
        exits+=static_cast<Count>(!drained);
    }
    // Dates count from the first possible launch in this window. After a
    // drain everything has arrived.
    const Encoder& late=slow_?*slow_:baseline_;
    Dates base{};
    if (first) {
        const Moment quick=baseline_.at(Site{first-1U});
        const Moment slow=late.at(Site{first-1U});
        const Kind kind=tape_.code[first-1U].kind;
        const bool gate=drain(kind) || kind==Kind::branch;
        base=gate?Dates{quick.finish,slow.finish}:Dates{quick.start,slow.start};
    }
    Pressure through=baseline_.live(Gap{first});
    for (Count k=0U;k<outside_.size();++k) {
        const Count id=outside_[k];
        names_[id]=none;
        const Bank bank=id<args?tape_.parameters[id]:tape_.code[id-args].bank;
        LiveIn value{bank,{}};
        if (id>=args) {
            value.arrival.minimum=std::max(baseline_.at(Site{id-args}).finish,base.minimum)-base.minimum;
            value.arrival.padded=std::max(late.at(Site{id-args}).finish,base.padded)-base.padded;
        }
        live_in_.push_back(value);
        withdraw(through,bank);
        if (last_[id]>end) live_out_.push_back(LiveOut{n+k,no_exit,0U,true});
    }
    Graph result{};
    result.architecture=architecture_;
    result.rows=rows_;
    result.edges=edges_;
    result.live_in=live_in_;
    result.live_out=live_out_;
    result.through=through;
    result.exits=exits;
    result.open=!drained;
    result.long_delay=unknown_;
    return result;
}

std::vector<Site> plan(const Tape& tape,const Encoder& baseline,const Architecture architecture,
                       const std::span<const Bound> services,const Grain grain,Planner& planner,
                       const bool relief) {
    const Count n=static_cast<Count>(tape.code.size());
    Extract extract(tape,baseline,architecture,services);
    std::vector<Site> order{};
    Count at=0U;
    while (at<n) {
        const Count first=at;
        while (at<n && !fence(tape.code[at].kind)) ++at;
        if (at-first>1U) {
            Graph graph=extract.graph(first,at);
            graph.relief=relief;
            std::span<const Site> found{};
            try {
                found=planner.order(graph,grain).order;
            } catch (const std::length_error&) {
                // Counted as refused. The window stays as it is.
            }
            if (!found.empty()) {
                if (order.empty()) {
                    order.resize(n);
                    for (Count i=0U;i<n;++i) order[i]=Site{i};
                }
                for (Count k=0U;k<at-first;++k) order[first+k]=Site{first+found[k].index};
            }
        }
        if (at<n) ++at;
    }
    return order;
}

Proposal propose(const Tape& tape,const Architecture architecture,const Grain grain,
                 const std::span<const Bound> services) {
    const Encoder baseline(tape,architecture);
    const Claim before=quote(tape,baseline,architecture,services);
    const Budget limits=budget(architecture);
    Proposal result{{},before,before};
    // A window may finish later in order to fit. If another one still does
    // not, the tape as a whole gains nothing it may be slower for. Then
    // plan once more with no window finishing later.
    for (const bool relief : {true,false}) {
        Planner planner{};
        std::vector<Site> order=plan(tape,baseline,architecture,services,grain,planner,relief);
        result.audit=planner.audit();
        if (order.empty()) break;
        const Tape next=rearranged(tape,order);
        std::vector<Bound> moved{};
        if (!services.empty()) {
            moved.reserve(services.size());
            for (const Site from : order) moved.push_back(services[from.index]);
        }
        const Encoder model(next,architecture);
        const Claim after=quote(next,model,architecture,moved);
        if (!improves(before,after,limits)) continue;
        bool later=false;
        if (on_line(limits) || fits(before.peak,limits) || !fits(after.peak,limits)) {
            later=exits_later(tape,baseline,model,order);
            if (!services.empty()) {
                const Encoder old(stretched(tape,architecture,services),architecture);
                const Encoder slow(stretched(next,architecture,moved),architecture);
                later|=exits_later(tape,old,slow,order);
            }
            later|=after.stretch>before.stretch;
        }
        if (later) continue;
        result.after=after;
        result.order=std::move(order);
        break;
    }
    return result;
}

bool exits_later(const Tape& tape,const Encoder& before,const Encoder& after,
                 const std::span<const Site> order) {
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count n=static_cast<Count>(tape.code.size());
    if (order.size()!=n) throw std::invalid_argument("order extent");
    std::vector<Count> place(n);
    for (Count k=0U;k<n;++k) place[order[k].index]=k;
    // Open ends before each site. A read whose producer has a smaller
    // count takes its value across one.
    std::vector<Count> ends(n+1U,0U);
    for (Count i=0U;i<n;++i) {
        const Kind kind=tape.code[i].kind;
        const bool open=kind==Kind::branch || kind==Kind::marker;
        ends[i+1U]=ends[i]+static_cast<Count>(open);
        if (open && after.at(Site{place[i]}).finish>before.at(Site{i}).finish) return true;
        for (Count k=i?tape.code[i-1U].inputs_end:0U;k<tape.code[i].inputs_end;++k) {
            const Count id=tape.operands[k].id;
            if (id==constant.id || id<args) continue;
            const Count from=id-args;
            if (ends[i]==ends[from+1U]) continue;
            if (after.at(Site{place[from]}).finish>before.at(Site{from}).finish) return true;
        }
    }
    return false;
}

Tape rearranged(const Tape& tape,const std::span<const Site> order) {
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count n=static_cast<Count>(tape.code.size());
    if (order.size()!=n) throw std::invalid_argument("order extent");
    std::vector<Count> name(n,none);
    Tape result{};
    result.parameters=tape.parameters;
    result.code.reserve(n);
    result.operands.reserve(tape.operands.size());
    result.exports=tape.exports;
    for (Count k=0U;k<n;++k) {
        const Count from=order[k].index;
        if (from>=n || name[from]!=none) throw std::invalid_argument("not a permutation");
        Operation op=tape.code[from];
        for (Count j=from?tape.code[from-1U].inputs_end:0U;j<op.inputs_end;++j) {
            Value value=tape.operands[j];
            if (value.id!=constant.id && value.id>=args) {
                if (name[value.id-args]==none) throw std::invalid_argument("read before its producer");
                value.id=args+name[value.id-args];
            }
            result.operands.push_back(value);
        }
        op.inputs_end=static_cast<Count>(result.operands.size());
        result.code.push_back(op);
        name[from]=k;
    }
    for (Value& value : result.exports)
        if (value.id>=args) value.id=args+name[value.id-args];
    return result;
}
} // namespace stx_priroda::stalls
