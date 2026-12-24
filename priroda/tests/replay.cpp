// Independent reference. Actually move the event in a vector of IDs,
// recompute every start in order, then count identities at every gap.
#include <stx_priroda/encoder.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <numeric>
#include <stdexcept>
#include <vector>

namespace {
using namespace stx_priroda;
constexpr Count absent = 9999999U;

struct Change {
    Count from{absent};
    Count before{absent};
    Count source{absent};
    Count destination{absent};
    Tick lag{};
    Count extend{absent};
    Tick extra{};
    Count split{absent};
    Tick insert_cost{};
};

struct Reference {
    Tick finish{};
    Pressure peak{};
    Pressure carried{};
    bool ok{true};
};

[[nodiscard]] bool same(const Pressure a, const Pressure b) {
    const bool equal = a.integer==b.integer && a.vector==b.vector && a.unresolved==b.unresolved;
    return equal;
}

[[nodiscard]] Count first(const Tape& trace, const Count i) {
    if (i == 0U) return 0U;
    return trace.code[i-1U].inputs_end;
}

[[nodiscard]] Reference replay(const Tape& tape, const Architecture arch, const Change edit) {
    const Budget model = budget(arch);
    const Count n = static_cast<Count>(tape.code.size());
    const Count args = static_cast<Count>(tape.parameters.size());
    std::vector<Count> sequence{};
    for (Count j = 0; j <= n; ++j) {
        if (j == edit.before) sequence.push_back(edit.from);
        if (j < n && j != edit.from) sequence.push_back(j);
    }
    std::vector<Count> begins(n+args,absent);
    std::vector<Count> ends(n+args,0U);
    std::fill_n(begins.begin(),args,0U);
    std::vector<Tick> ready(n+args,0U);
    std::vector<Tick> issued{};
    std::vector<Tick> memory{};
    std::vector<Tick> stores{};
    std::vector<Tick> heavy{};
    Tick gate = 0;
    Tick prior = 0;
    Tick store_done = 0;
    Tick access_done = 0;
    Reference result{};
    for (Count index = 0; index < n; ++index) {
        const Count j = sequence[index];
        const Operation& op = tape.code[j];
        if (index == edit.split) {
            result.finish += edit.insert_cost;
            gate = result.finish;
            issued.clear();
            memory.clear();
            stores.clear();
            heavy.clear();
        }
        Tick t = std::max(gate,prior);
        for (Count k = first(tape,j); k < op.inputs_end; ++k) {
            const Count use = tape.operands[k].id;
            if (begins[use] == absent) {
                result.ok = false;
                return result;
            }
            t = std::max(t,ready[use]);
            ends[use] = index+1U;
        }
        if (j == edit.destination) t = std::max(t,ready[args+edit.source]+edit.lag);
        const bool anchor = op.kind==Kind::call || op.kind==Kind::fixed_call ||
                            op.kind==Kind::ordered_call || op.kind==Kind::external_call ||
                            op.kind==Kind::cut || op.kind==Kind::opaque;
        const bool access = op.kind==Kind::load || op.kind==Kind::store;
        const bool delayed = op.kind==Kind::multiply || op.kind==Kind::divide;
        if (anchor) {
            t = std::max(t,result.finish);
            issued.clear();
            memory.clear();
            heavy.clear();
            stores.clear();
        } else if (op.kind != Kind::marker) {
            if (issued.size() >= model.issue) t = std::max(t,issued[issued.size()-model.issue]+1U);
            if (access) {
                if (memory.size() >= model.memory) t = std::max(t,memory[memory.size()-model.memory]+1U);
                t = std::max(t,store_done);
            }
            if (op.kind==Kind::store) {
                t = std::max(t,access_done);
                if (!stores.empty()) t = std::max(t,stores.back()+1U);
            }
            if (delayed && !heavy.empty()) t = std::max(t,heavy.back()+1U);
            issued.push_back(t);
        }
        const Tick duration = op.charge + (j==edit.extend ? edit.extra : 0U);
        const Tick finish = t+duration;
        if (anchor || op.kind==Kind::branch) gate=finish;
        if (delayed) heavy.push_back(t);
        if (access) {
            memory.push_back(t);
            access_done=std::max(access_done,finish);
        }
        if (op.kind==Kind::store) {
            stores.push_back(t);
            store_done=finish;
        }
        begins[args+j]=index+1U;
        ready[args+j]=finish;
        prior=t;
        result.finish=std::max(result.finish,finish);
    }
    if (edit.split == n) result.finish+=edit.insert_cost;
    for (const Value value : tape.exports) ends[value.id]=n+1U;
    for (Count gap=0;gap<=n;++gap) {
        Pressure p{};
        for (Count id=0;id<n+args;++id) {
            if (begins[id]>gap || ends[id]<=gap) continue;
            const Bank b = id<args ? tape.parameters[id] : tape.code[id-args].bank;
            if (b==Bank::integer) ++p.integer;
            if (b==Bank::vector) ++p.vector;
            if (b==Bank::unknown) ++p.unresolved;
            if (edit.from!=absent && gap==begins[args+edit.from] && id!=args+edit.from) {
                if (b==Bank::integer) ++result.carried.integer;
                if (b==Bank::vector) ++result.carried.vector;
                if (b==Bank::unknown) ++result.carried.unresolved;
            }
        }
        result.peak.integer=std::max(result.peak.integer,p.integer);
        result.peak.vector=std::max(result.peak.vector,p.vector);
        result.peak.unresolved=std::max(result.peak.unresolved,p.unresolved);
    }
    return result;
}

struct Stream {
    std::uint32_t state{71123U};
    [[nodiscard]] Count next(const Count maximum) {
        state^=state<<13U;
        state^=state>>17U;
        state^=state<<5U;
        const Count result=state%maximum;
        return result;
    }
};

void generate(Tape& tape, Stream& stream, const Count n) {
    tape.parameters={Bank::integer,Bank::vector,Bank::integer};
    constexpr std::array<Kind,18> kinds{Kind::compute,Kind::compute,Kind::call,Kind::load,Kind::call,
        Kind::multiply,Kind::store,Kind::branch,Kind::divide,Kind::call,Kind::decision,Kind::marker,
        Kind::cut,Kind::opaque,Kind::fixed_call,Kind::load,Kind::ordered_call,Kind::external_call};
    constexpr std::array<Bank,4> types{Bank::none,Bank::vector,Bank::integer,Bank::unknown};
    for (Count j=0;j<n;++j) {
        std::array<Value,5> inputs{};
        const Count len=stream.next(6U);
        for (Count k=0;k<len;++k) inputs[k]=Value{stream.next(j+3U)};
        const Kind kind=kinds[stream.next(18U)];
        const Tick duration=kind==Kind::marker || kind==Kind::cut ? 0U : stream.next(17U)+1U;
        const Bank bank=types[stream.next(4U)];
        const Value id=tape.append(kind,bank,duration,std::span<const Value>(inputs.data(),len));
        if (stream.next(6U)==0U) tape.exports.push_back(id);
    }
}

void require(const bool result, const char* message, const Count a, const Count b) {
    if (result) return;
    std::fprintf(stderr,"%s at %u %u\n",message,a,b);
    throw std::logic_error(message);
}

[[nodiscard]] Tick total(const Quote& quote) {
    const Price& value=std::get<Price>(quote);
    return value.finish;
}

void check(const Tape& tape, const Architecture machine, std::array<Count,5>& counts) {
    const Encoder index(tape,machine);
    const Reference base=replay(tape,machine,Change{});
    const Count n=static_cast<Count>(tape.code.size());
    const Summary record=index.summary();
    require(record.finish==base.finish && same(record.peak,base.peak),"baseline",n,0U);
    require(record.site_visits<=6U*n,"linear bound",n,0U);
    ++counts[0];
    for (Count i=0;i<=n;++i) {
        const Reference split=replay(tape,machine,Change{.split=i,.insert_cost=5U});
        require(split.finish==total(index.split(Gap{i},5U)),"split",n,i);
        ++counts[1];
        if (i==n) break;
        const Site site{i};
        const Response response=index.sensitivity(site);
        if (tape.code[i].charge != 0U) {
            const Sensitivity range=std::get<Sensitivity>(response);
            require(!range.hidden_extra || !range.recoverable,"slack and saving",n,i);
            Tape faster = tape;
            faster.code[i].charge = 1U;
            const Reference less = replay(faster,machine,Change{});
            require(less.finish==total(index.retime(site,1U)),"faster",n,i);
            require(less.finish+range.recoverable==base.finish,"reduction ceiling",n,i);
            const Reference extra=replay(tape,machine,Change{.extend=i,.extra=range.hidden_extra+1U});
            require(extra.finish==base.finish+1U,"extra threshold",n,i);
            const Tick half=1U+tape.code[i].charge/2U;
            faster.code[i].charge=half;
            const Tick saved=std::min(range.recoverable,tape.code[i].charge-half);
            const Reference middle=replay(faster,machine,Change{});
            require(middle.finish+saved==base.finish,"partial reduction",n,i);
        } else {
            require(std::holds_alternative<Refusal>(response),"marker has no charge",n,i);
            require(std::holds_alternative<Refusal>(index.retime(site,1U)),"refuse marker",n,i);
        }
        const Reference extension=replay(tape,machine,Change{.extend=i,.extra=17U});
        require(extension.finish==total(index.extend(site,17U)),"delay",n,i);
        ++counts[2];
        for (Count j=i+1U;j<n;++j) {
            const Tick lag=record.work.unknown_calls!=0U && !index.same_piece(site,Site{j}) ? 0U : 13U;
            const Reference edge=replay(tape,machine,Change{.source=i,.destination=j,.lag=lag});
            if (edge.finish!=total(index.edge(site,Site{j},lag))) {
                std::fprintf(stderr,"N %u base %zu expected %zu actual %zu\n",n,
                             static_cast<std::size_t>(base.finish),static_cast<std::size_t>(edge.finish),
                             static_cast<std::size_t>(total(index.edge(site,Site{j},lag))));
                for(Count p=0;p<n;++p) {
                    const Moment time=index.at(Site{p});
                    std::fprintf(stderr,"%u op%u %zu..%zu tail %zu\n",p,static_cast<unsigned>(tape.code[p].kind),
                               static_cast<std::size_t>(time.start),static_cast<std::size_t>(time.finish),
                               static_cast<std::size_t>(time.tail));
                }
            }
            require(edge.finish==total(index.edge(site,Site{j},lag)),"edge",i,j);
            ++counts[3];
        }
        const Interval range=index.limits(site);
        if (!std::holds_alternative<Limits>(range)) continue;
        const Limits legal=std::get<Limits>(range);
        for (Count j=0;j<=n;++j) {
            const Quote answer=index.move(site,Gap{j});
            bool crosses=false;
            for (Count k=std::min(i,j);k<std::max(i,j);++k) {
                const Kind op=tape.code[k].kind;
                if (k==i) continue;
                if (op==Kind::branch || op==Kind::fixed_call || op==Kind::opaque ||
                    op==Kind::ordered_call || op==Kind::external_call) crosses=true;
                const Kind moving=tape.code[i].kind;
                if ((moving==Kind::ordered_call || moving==Kind::external_call) &&
                    op!=Kind::compute && op!=Kind::multiply && op!=Kind::decision) crosses=true;
            }
            const Reference full=replay(tape,machine,Change{.from=i,.before=j});
            const bool allowed=!crosses && full.ok;
            require(allowed==(j>=legal.first.index && j<=legal.last.index),"limit",i,j);
            require(allowed==std::holds_alternative<Price>(answer),"legality",i,j);
            if (!allowed) continue;
            require(full.finish==total(answer),"move",i,j);
            const Inventory after=index.move_pressure(site,Gap{j});
            require(same(full.peak,std::get<Pressure>(after)),"pressure",i,j);
            require(same(full.carried,std::get<Pressure>(index.carried(site,Gap{j}))),"carried",i,j);
            ++counts[4];
        }
    }
}
}

int main() {
    try {
        Stream stream{};
        std::array<Count,5> counts{};
        for (Count i=0;i<640U;++i) {
            Tape tape{};
            generate(tape,stream,i%33U);
            check(tape,Architecture::arm64,counts);
            check(tape,Architecture::x86_64,counts);
        }
        std::printf("streams %u splits %u delays %u edges %u moves %u\n",
                    counts[0],counts[1],counts[2],counts[3],counts[4]);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
