#include "regions.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace stx_priroda::hierarchy::detail {

Count begin(const Tape& tape,const Count i) noexcept {
    if (!i) return 0U;
    return tape.code[i-1U].inputs_end;
}

Bank bank(const Tape& tape,const Count value) noexcept {
    if (value<tape.parameters.size()) return tape.parameters[value];
    return tape.code[value-tape.parameters.size()].bank;
}

bool call(const Kind k) noexcept {
    const bool result=k==Kind::call || k==Kind::ordered_call ||
                      k==Kind::external_call || k==Kind::fixed_call;
    return result;
}

bool drain(const Kind k) noexcept {
    const bool result=call(k) || k==Kind::opaque || k==Kind::cut;
    return result;
}

bool arithmetic(const Kind k) noexcept {
    const bool result=k==Kind::compute || k==Kind::multiply || k==Kind::decision;
    return result;
}

bool movable(const Kind k) noexcept {
    const bool result=arithmetic(k) || k==Kind::load || k==Kind::store || k==Kind::divide ||
                      (call(k) && k!=Kind::fixed_call);
    return result;
}

namespace {
using dispatch::capacity;
using dispatch::maximum_delay;
using dispatch::Scene;
using dispatch::Order;
using dispatch::Result;
constexpr Count missing=std::numeric_limits<Count>::max();

struct Range { Count first{}; Count end{}; };

[[nodiscard]] Count narrow(const Tick t) noexcept {
    const Count bounded=static_cast<Count>(std::min<Tick>(t,maximum_delay));
    return bounded;
}

struct Facts {
    std::vector<Count> last{};
    std::vector<Count> demand{};
};

// Count each identity until its last use, even across a window or drain.
// The downstream clock only affects priority. The full replay, with all
// original delays, is the authority on the cost of the proposed layout.
void dependencies(const Tape& input,const std::vector<Count>& estimates,Facts& facts) {
    const Count args=static_cast<Count>(input.parameters.size());
    const Count n=static_cast<Count>(input.code.size());
    facts.last.assign(args+n,0U);
    facts.demand.assign(args+n,0U);
    for (const Value export_id : input.exports) facts.last[export_id.id]=n+1U;
    for (Count end=n;end>0U;--end) {
        const Count i=end-1U;
        const Operation& op=input.code[i];
        const Count hint=estimates.empty()?0U:estimates[i];
        const Count downstream=narrow(op.charge+hint+facts.demand[args+i]);
        for (Count j=begin(input,i);j<op.inputs_end;++j) {
            const Count id=input.operands[j].id;
            if (id==constant.id) continue;
            facts.last[id]=std::max(facts.last[id],end);
            facts.demand[id]=std::max(facts.demand[id],downstream);
        }
    }
}

struct Scratch {
    Tape local{};
    std::array<Count,dispatch::input_capacity> sources{};
    dispatch::Entry entry{};
    dispatch::Interface boundary{};
    Scene scene{};
    void clear() {
        local.parameters.clear();
        local.code.clear();
        local.operands.clear();
        local.exports.clear();
        entry=dispatch::Entry{};
        boundary=dispatch::Interface{};
    }
};

struct Inputs {
    const Tape& tape;
    const Encoder& baseline;
    const Facts& facts;
    const std::vector<Count>& estimates;
    Architecture arch{};
};

[[nodiscard]] Tick origin(const Inputs& in,const Count first) {
    if (first==0U) return 0U;
    const Moment m=in.baseline.at(Site{first-1U});
    if (drain(in.tape.code[first-1U].kind)) return m.finish;
    return m.start;
}

[[nodiscard]] bool window(const Inputs& in,const Range range,Scratch& s) {
    s.clear();
    Tape& local=s.local;
    const Tape& tape=in.tape;
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count first=args+range.first;
    const Tick base=origin(in,range.first);
    s.entry.carried=in.baseline.live(Gap{range.first});
    // Arguments are assigned before numbering any local definitions.
    for (Count k=begin(tape,range.first);k<begin(tape,range.end);++k) {
        const Count id=tape.operands[k].id;
        if (id>=first) continue;
        const Count used=static_cast<Count>(local.parameters.size());
        const Count* const found=std::find(s.sources.data(),s.sources.data()+used,id);
        if (found!=s.sources.data()+used) continue;
        if (used==dispatch::input_capacity) return false;
        const Bank value=bank(tape,id);
        if (value==Bank::none || value==Bank::unknown) return false;
        local.parameters.push_back(value);
        s.sources[used]=id;
        decrement(s.entry.carried,value);
        if (in.facts.last[id]>range.end) local.exports.push_back(Value{used});
        if (id>=args) {
            const Tick ready=in.baseline.at(Site{id-args}).finish;
            if (ready>base) {
                if (ready-base>maximum_delay) return false;
                s.entry.ready[used]=static_cast<Count>(ready-base);
            }
        }
    }
    const Count external=static_cast<Count>(local.parameters.size());
    for (Count i=range.first;i<range.end;++i) {
        Operation job=tape.code[i];
        if (!in.estimates.empty()) job.charge+=in.estimates[i];
        if (job.inputs_end-begin(tape,i)>capacity*(capacity+dispatch::input_capacity)) return false;
        for (Count k=begin(tape,i);k<job.inputs_end;++k) {
            const Count id=tape.operands[k].id;
            Count mapped=constant.id;
            if (id<first) {
                const Count* const found=std::find(s.sources.data(),s.sources.data()+external,id);
                mapped=static_cast<Count>(found-s.sources.data());
            } else if (id!=constant.id) {
                mapped=external+(id-first);
            }
            local.operands.push_back(Value{mapped});
        }
        const Count position=i-range.first;
        job.inputs_end=static_cast<Count>(local.operands.size());
        local.code.push_back(job);
        if (in.facts.last[args+i]>range.end) local.exports.push_back(Value{external+position});
        s.boundary.demand[position]=in.facts.demand[args+i];
    }
    const dispatch::Validation valid=s.scene.prepare_scope(local,s.boundary);
    const bool ok=std::holds_alternative<std::monostate>(valid);
    return ok;
}

[[nodiscard]] bool related(const Tape& tape,const Count first,const Count site) noexcept {
    const Count own=static_cast<Count>(tape.parameters.size())+first;
    for (Count j=begin(tape,site);j<tape.code[site].inputs_end;++j) {
        const Count id=tape.operands[j].id;
        if (id!=constant.id && id>=own) return true;
    }
    return false;
}

// An island is a contiguous data-dependent run or one surviving call.
// Contracts may have multiple exits. Their value identities are kept in
// the expanded layout and are never represented by a single fake register.
struct Islands {
    std::array<Range,capacity> blocks{};
    std::array<Count,capacity*capacity> owner{};
    Count count{};
    Count partition(const Tape& tape,const Count first,const Count limit) {
        count=0U;
        Count pos=first;
        while (pos<limit && count<capacity) {
            const Count start=pos;
            ++pos;
            if (!call(tape.code[start].kind)) {
                while (pos<limit && pos-start<capacity && !call(tape.code[pos].kind) &&
                       related(tape,start,pos)) ++pos;
            }
            blocks[count]=Range{start,pos};
            std::fill(owner.begin()+(start-first),owner.begin()+(pos-first),count);
            ++count;
        }
        return pos;
    }
};

// Estimate each island's intrinsic work using its original operations,
// with incoming values ready. These local prices are priorities only.
[[nodiscard]] Tick intrinsic(const Tape& tape,const Range slice,const Architecture arch,Tape& local) {
    if (slice.end-slice.first==1U) return tape.code[slice.first].charge;
    const Count first=static_cast<Count>(tape.parameters.size())+slice.first;
    // Consecutive consumers leave no overlap. With positive durations
    // their summed charge is exact and no isolated index is necessary.
    Tick path=tape.code[slice.first].charge;
    Count next=slice.first+1U;
    while (next<slice.end && related(tape,next-1U,next)) {
        path+=tape.code[next].charge;
        ++next;
    }
    if (next==slice.end) return path;
    local.code.clear();
    local.operands.clear();
    for (Count i=slice.first;i<slice.end;++i) {
        Operation job=tape.code[i];
        for (Count j=begin(tape,i);j<job.inputs_end;++j) {
            const Count v=tape.operands[j].id;
            if (v>=first && v!=constant.id) local.operands.push_back(Value{v-first});
        }
        job.inputs_end=static_cast<Count>(local.operands.size());
        local.code.push_back(job);
    }
    const Encoder isolated(local,arch);
    return isolated.summary().finish;
}

// The contracted graph has timing edges for every cross-island value
// and ordering edge. We expand and charge actual storage before adoption.
[[nodiscard]] bool contract(const Inputs& in,const Islands& pieces,Scratch& s,Tape& local) {
    s.clear();
    Count reads=0;
    Count last_store=0;
    Count last_ordered=0;
    Count effects=0;
    const Tape& tape=in.tape;
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count first=pieces.blocks[0].first;
    const Count end=pieces.blocks[pieces.count-1U].end;
    for (Count h=0;h<pieces.count;++h) {
        const Range part=pieces.blocks[h];
        const Count bit=Count{1}<<h;
        Count edges=0;
        const Kind head=tape.code[part.first].kind;
        const Kind kind=call(head)?head:Kind::compute;
        const Count extra=in.estimates.empty()?0U:in.estimates[part.first];
        const Tick duration=intrinsic(tape,part,in.arch,local)+extra;
        if (!duration || duration>maximum_delay) return false;
        Count tail=0;
        for (Count i=part.first;i<part.end;++i) {
            const Operation& job=tape.code[i];
            if (in.facts.last[args+i]>end) tail=std::max(tail,in.facts.demand[args+i]);
            for (Count j=begin(tape,i);j<job.inputs_end;++j) {
                const Count id=tape.operands[j].id;
                if (id==constant.id || id<args+first) continue;
                const Count producer=pieces.owner[id-args-first];
                edges|=Count{1}<<producer;
            }
            if (job.kind==Kind::load || job.kind==Kind::call) {
                edges|=last_store;
                reads|=bit;
            }
            if (job.kind==Kind::store) {
                edges|=last_store|reads;
                last_store=bit;
                reads=0U;
            }
            if (!arithmetic(job.kind)) {
                edges|=last_ordered;
                if (job.kind==Kind::ordered_call || job.kind==Kind::external_call) {
                    edges|=effects;
                    last_ordered=bit;
                }
                effects|=bit;
            }
        }
        s.boundary.predecessors[h]=edges&~bit;
        s.boundary.demand[h]=tail;
        s.local.code.push_back(Operation{kind,Bank::none,0U,duration});
    }
    const dispatch::Validation valid=s.scene.prepare_scope(s.local,s.boundary);
    const bool ok=std::holds_alternative<std::monostate>(valid);
    return ok;
}

void choose(const Inputs& in,const Phase phase,Level& audit,std::vector<Site>& order) {
    const Tape& tape=in.tape;
    const Count n=static_cast<Count>(tape.code.size());
    Scratch s{};
    Islands pieces{};
    Tape local{};
    Count at=0;
    while (at<n) {
        const Count start=at;
        bool calls=false;
        while (at<n) {
            const Kind k=tape.code[at].kind;
            if (!movable(k) || (phase==Phase::leaf && call(k))) break;
            calls|=call(k);
            ++at;
        }
        if (start==at) {
            ++at;
            continue;
        }
        if (phase==Phase::invocation && !calls) continue;
        Count cursor=start;
        while (cursor<at) {
            const Count first=cursor;
            if (phase==Phase::group) cursor=pieces.partition(tape,first,at);
            else cursor=std::min(at,first+capacity);
            if (cursor-first<2U) continue;
            if (phase==Phase::group && (pieces.count==1U || pieces.count==cursor-first)) continue;
            if (phase==Phase::invocation) {
                bool has_call=false;
                for (Count j=first;j<cursor;++j) has_call|=call(tape.code[j].kind);
                if (!has_call) continue;
            }
            ++audit.proposed;
            const bool valid=phase==Phase::group ? contract(in,pieces,s,local)
                                                  : window(in,Range{first,cursor},s);
            if (!valid) {
                ++audit.blocked;
                continue;
            }
            const Result proposed=s.scene.schedule(in.arch,dispatch::Policy::slack,s.entry);
            const Order* choice=std::get_if<Order>(&proposed);
            if (choice==nullptr) {
                ++audit.blocked;
                continue;
            }
            const Order& permutation=*choice;
            Count index=first;
            bool changed=false;
            for (Count j=0;j<permutation.length;++j) {
                const Count from=permutation.sites[j].index;
                changed|=from!=j;
                const Range source=phase==Phase::group?pieces.blocks[from]:Range{first+from,first+from+1U};
                for (Count k=source.first;k<source.end;++k) {
                    order[index]=Site{k};
                    ++index;
                }
            }
            if (index!=cursor) throw std::logic_error("broken region extent");
            audit.reordered+=static_cast<Count>(changed);
        }
    }
}

} // namespace

void apply(const Layout& input,const std::vector<Site>& order,Layout& output) {
    const Tape& source=input.tape;
    const Count args=static_cast<Count>(source.parameters.size());
    const Count n=static_cast<Count>(source.code.size());
    Tape& tape=output.tape;
    tape.parameters=source.parameters;
    tape.operands.reserve(source.operands.size());
    tape.code.reserve(n);
    tape.exports.reserve(source.exports.size());
    output.links.reserve(input.links.size());
    output.positions.reserve(n);
    if (!input.estimates.empty()) output.estimates.reserve(n);
    std::vector<Count> renamed(n,missing);
    std::vector<Count> child(n,missing);
    for (const Binding& b : input.links) child[b.call.index]=b.callee.index;
    for (Count k=0;k<n;++k) {
        const Count i=order[k].index;
        if (i>=n || renamed[i]!=missing) throw std::logic_error("not a permutation");
        Operation job=source.code[i];
        for (Count j=begin(source,i);j<job.inputs_end;++j) {
            Value v=source.operands[j];
            if (v.id!=constant.id && v.id>=args) {
                const Count producer=renamed[v.id-args];
                if (producer==missing) throw std::logic_error("crossed producer");
                v.id=args+producer;
            }
            tape.operands.push_back(v);
        }
        job.inputs_end=static_cast<Count>(tape.operands.size());
        tape.code.push_back(job);
        output.positions.push_back(input.positions[i]);
        if (!input.estimates.empty()) output.estimates.push_back(input.estimates[i]);
        if (child[i]!=missing) output.links.push_back(Binding{Site{k},Function{child[i]}});
        renamed[i]=k;
    }
    for (Value v : source.exports) {
        if (v.id>=args) v.id=args+renamed[v.id-args];
        tape.exports.push_back(v);
    }
}

void propose(const Layout& input,const Encoder& baseline,const Architecture arch,
             const Phase phase,Level& audit,Layout& output) {
    const Count n=static_cast<Count>(input.tape.code.size());
    Facts facts{};
    dependencies(input.tape,input.estimates,facts);
    std::vector<Site> order(n);
    for (Count i=0;i<n;++i) order[i]=Site{i};
    const Inputs in{input.tape,baseline,facts,input.estimates,arch};
    choose(in,phase,audit,order);
    if (audit.reordered) apply(input,order,output);
}
} // namespace stx_priroda::hierarchy::detail
