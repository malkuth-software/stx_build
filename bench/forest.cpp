// A separate population. Call sites, their inputs, fan-out, live lanes,
// long chains and shared ancestors vary. There is no planted answer.
#include <stx_priroda/hierarchy.hpp>
#include "../tests/frame_oracle.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace stx_priroda;
using Word=std::uint64_t;
using Clock=std::chrono::steady_clock;
constexpr Count lanes=6U;
constexpr Count capacity=112U;
constexpr Count levels=7U;
using Arguments=std::array<Word,lanes>;

void check(const bool ok) {
    if (!ok) throw std::logic_error("hierarchy invariant failed");
}

struct Stream {
    Word state{};
    [[nodiscard]] Count draw(const Count n) noexcept {
        state=state*6364136223846793005ULL+1442695040888963407ULL;
        const Word scaled=(state>>32U)*n;
        return static_cast<Count>(scaled>>32U);
    }
};

struct Family {
    std::array<Count,levels> arity{};
    Stream source{};
    explicit Family(const Word seed) : source{seed} {}

    [[nodiscard]] Function append(Program& p,const Count index) {
        Tape tape{};
        const Count count=2U+source.draw(lanes-1U);
        arity[index]=count;
        tape.parameters.assign(count,Bank::integer);
        tape.code.reserve(capacity);
        tape.operands.reserve(capacity*2U);
        std::vector<Binding> bindings{};
        bindings.reserve(2U);
        std::array<Value,lanes> pool{};
        for (Count i=0;i<count;++i) pool[i]=Value{i};
        const Count n=8U+source.draw(source.draw(8U)==0U?89U:21U);
        const Count one=index?source.draw(n):n;
        const Count another=index && source.draw(3U)?source.draw(n):n;
        // Every site feeds a later consumer or the return value. The
        // second call can point to any preceding definition.
        for (Count i=0;i<n;++i) {
            const Count chosen=source.draw(count);
            std::array<Value,lanes> args{};
            args[0]=pool[chosen];
            const bool invocation=i==one || i==another;
            Count inputs=1U;
            Count price=1U;
            Kind kind=Kind::compute;
            if (invocation) {
                const Count target=i==one?index-1U:source.draw(index);
                bindings.push_back(Binding{Site{i},Function{target}});
                inputs=arity[target];
                for (Count j=1U;j<inputs;++j) args[j]=pool[source.draw(count)];
                constexpr std::array<Kind,5> effects{Kind::call,Kind::call,Kind::call,Kind::ordered_call,Kind::fixed_call};
                kind=effects[source.draw(5U)];
                price=1U+source.draw(4U);
            } else {
                constexpr std::array<Kind,8> ops{Kind::load,Kind::compute,Kind::multiply,Kind::divide,
                    Kind::multiply,Kind::load,Kind::compute,Kind::compute};
                kind=ops[source.draw(8U)];
                if (kind==Kind::load) price=2U+source.draw(15U);
                else {
                    inputs=2U;
                    args[1]=pool[source.draw(count)];
                    if (kind==Kind::multiply) price=3U;
                    if (kind==Kind::divide) price=12U;
                }
            }
            const std::span<const Value> live(args.data(),inputs);
            pool[chosen]=tape.append(kind,Bank::integer,price,live);
        }
        for (Count i=1U;i<count;++i) {
            const std::array<Value,2> pair{pool[0],pool[i]};
            pool[0]=tape.append(Kind::compute,Bank::integer,1U,pair);
        }
        tape.exports.push_back(pool[0]);
        const Contract c{1U+index,Bank::integer,Effects::independent};
        const Function id=p.add(c,std::move(tape),bindings);
        return id;
    }
};

// Execute a concrete, pure definition for each service. Calls consume
// their argument values in tape order. Alias, exceptions and I/O have
// no part in this test. The generator above limits recursion to 7.
struct Interpreter {
    std::array<Word,256> table{};
    Interpreter() {
        Stream s{3281087U};
        for (Word& v : table) v=s.draw(0xffffffffU);
    }
    [[nodiscard]] Word run(const Program& p,const Function id,const Arguments& a) const {
        const Tape& t=p.trace(id);
        const std::span<const Binding> links=p.bindings(id);
        const Count base=static_cast<Count>(t.parameters.size());
        check(base<=lanes && t.code.size()+base<=capacity);
        std::array<Word,capacity> r{};
        std::copy_n(a.begin(),base,r.begin());
        Count cursor=0;
        Count call=0;
        Count slot=base;
        for (const Operation& item : t.code) {
            Arguments values{};
            Count arg=0;
            while (cursor<item.inputs_end) {
                const Count v=t.operands.at(cursor).id;
                check(v<slot && arg<lanes);
                values[arg]=r[v];
                ++arg;
                ++cursor;
            }
            const Word x=values[0];
            const Word y=values[1];
            switch (item.kind) {
            case Kind::compute: r[slot]=std::rotl(x,17)^y; break;
            case Kind::multiply: r[slot]=x*(y|1U); break;
            case Kind::divide: r[slot]=x/(y|1U); break;
            case Kind::load: r[slot]=table[x&255U]; break;
            case Kind::call:
            case Kind::fixed_call:
            case Kind::ordered_call:
                check(call<links.size() && slot-base==links[call].call.index);
                r[slot]=run(p,links[call].callee,values);
                ++call;
                break;
            default: throw std::logic_error("unsupported operation");
            }
            ++slot;
        }
        check(call==links.size());
        const Word result=r.at(t.exports.at(0).id);
        return result;
    }
};

struct Totals {
    Tick ns{};
    Tick bodies{};
    Tick invocations{};
    Tick sites{};
    Tick original{};
    Tick final{};
    Tick floor{};
    Tick changed{};
    Tick pressure{};
    Tick fit{};
    Tick certified{};
    Tick joint{};
    Tick leaf{};
    Tick groups{};
    Tick calls{};
    Tick moved{};
    Tick inherited_only{};
    Tick parent_gain{};
    Tick digest{};
    Tick complete{};
    Tick feasible_gain{};
    Tick feasible_before{};
    Tick feasible_after{};
    Tick pairs_before{};
    Tick pairs_after{};
};

void test(const Architecture arch,const Count index,const Interpreter& execute,
          const hierarchy::Storage storage,Totals& m) {
    const Word seed=2026122271ULL+static_cast<Word>(index)*0xd1342543de82ef95ULL;
    Family factory(seed);
    Program p(arch);
    const Count depth=4U+index%4U;
    Function root{};
    for (Count i=0;i<depth;++i) root=factory.append(p,i);
    const Clock::time_point start=Clock::now();
    const hierarchy::Solution out=hierarchy::solve(p,{},storage);
    const std::chrono::nanoseconds elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start);
    m.ns+=static_cast<Tick>(elapsed.count());
    frame_oracle::verify(p,out);
    const hierarchy::Record& r=out.records[root.index];
    check(r.depth==depth && r.opaque==0U);
    const hierarchy::Expansion before=hierarchy::expand(p,root,100000U);
    const hierarchy::Expansion after=hierarchy::expand(out.program,root,100000U);
    check(before.operations==after.operations && before.invocations==after.invocations);
    check(before.finish==r.original.elapsed && after.finish==r.selected.elapsed && before.finish>=after.finish);
    check(before.waits==r.waits_before && after.waits==r.waits_after);
    check(before.peak.integer==r.original.peak.integer && after.peak.integer==r.selected.peak.integer);
    check(after.peak.integer<=before.peak.integer && after.peak.integer>=r.minimum.peak.integer);
    Arguments args{};
    for (Word& a : args) a=factory.source.draw(0xffffffffU);
    const Word expected=execute.run(p,root,args);
    check(expected==execute.run(out.program,root,args));
    m.digest=std::rotl(m.digest,3)^expected;
    p.select(root);
    Tick exact=0U;
    for (Count i=0;i<depth;++i) {
        const hierarchy::Record& body=out.records[i];
        const Tick times=p.visits(Function{i});
        const Tick local=body.inherited.elapsed-body.selected.elapsed;
        exact+=local*times;
        m.leaf+=times*(body.inherited.elapsed-body.micro.elapsed);
        m.groups+=times*(body.micro.elapsed-body.regions.elapsed);
        m.calls+=times*(body.regions.elapsed-body.selected.elapsed);
        m.moved+=body.call_moves;
    }
    check(before.finish-after.finish==exact);
    m.bodies+=p.size();
    m.invocations+=before.invocations;
    m.sites+=before.operations;
    m.original+=before.finish;
    m.final+=after.finish;
    m.floor+=r.minimum.elapsed;
    m.changed+=static_cast<Tick>(after.finish<before.finish);
    m.pressure+=static_cast<Tick>(after.peak.integer<before.peak.integer);
    const bool fit=after.peak.integer<=budget(arch).integer_values;
    m.fit+=static_cast<Tick>(fit);
    const bool minimum=fit && after.finish==r.minimum.elapsed;
    m.certified+=static_cast<Tick>(minimum);
    m.joint+=static_cast<Tick>(minimum && after.peak.integer==r.minimum.peak.integer);
    m.inherited_only+=static_cast<Tick>(exact && r.inherited.elapsed==r.selected.elapsed);
    m.parent_gain+=static_cast<Tick>(r.inherited.elapsed>r.selected.elapsed);
    const Count limit=budget(arch).integer_values;
    if (r.original.frames.local_peak.integer<=limit) {
        check(r.selected.frames.local_peak.integer<=limit);
        check(r.original.frames.integer_pairs>=r.selected.frames.integer_pairs);
        ++m.complete;
        m.feasible_gain+=static_cast<Tick>(exact!=0U);
        m.feasible_before+=before.finish;
        m.feasible_after+=after.finish;
        m.pairs_before+=r.original.frames.integer_pairs;
        m.pairs_after+=r.selected.frames.integer_pairs;
    }
}

void show(const Totals& r,const Count n,const char* model,const char* storage) {
    check(r.original-r.final==r.leaf+r.groups+r.calls);
    check(r.changed==r.parent_gain+r.inherited_only);
    std::printf("{\"model\":\"%s\",\"graphs\":%u,\"bodies\":%" PRIu64 ",\"invocations\":%" PRIu64
                ",\"expanded_ops\":%" PRIu64 ",\"before\":%" PRIu64 ",\"after\":%" PRIu64
                ",\"floor\":%" PRIu64 ",\"faster\":%" PRIu64 ",\"lower_peak\":%" PRIu64
                ",\"in_budget\":%" PRIu64 ",\"time_bound\":%" PRIu64 ",\"joint_bound\":%" PRIu64
                ",\"micro\":%" PRIu64 ",\"groups\":%" PRIu64 ",\"calls\":%" PRIu64
                ",\"moves\":%" PRIu64 ",\"inherited_only\":%" PRIu64 ",\"root_gain\":%" PRIu64
                ",\"digest\":%" PRIu64 ",\"solve_ns\":%" PRIu64 ",\"policy\":\"%s\""
                ",\"frames_complete\":%" PRIu64 ",\"feasible_gain\":%" PRIu64
                ",\"feasible_before\":%" PRIu64 ",\"feasible_after\":%" PRIu64
                ",\"pairs_before\":%" PRIu64 ",\"pairs_after\":%" PRIu64 "}\n",
                model,n,r.bodies,r.invocations,r.sites,r.original,r.final,r.floor,r.changed,r.pressure,r.fit,
                r.certified,r.joint,r.leaf,r.groups,r.calls,r.moved,r.inherited_only,r.parent_gain,r.digest,r.ns,
                storage,r.complete,r.feasible_gain,r.feasible_before,r.feasible_after,r.pairs_before,r.pairs_after);
}
}

int main(const int argc,char** argv) {
    if (argc!=3) return 2;
    try {
        const std::string_view policy(argv[2]);
        if (policy!="frames" && policy!="resident") return 2;
        const hierarchy::Storage storage=policy=="frames"?hierarchy::Storage::save_across_calls:
                                                           hierarchy::Storage::resident;
        const std::string_view text(argv[1]);
        Count n=0;
        const char* end=text.data()+text.size();
        const std::from_chars_result parsed=std::from_chars(text.data(),end,n);
        if (parsed.ec!=std::errc{} || parsed.ptr!=end || !n || n>1000000U) return 2;
        const Interpreter interpreter{};
        Totals arm{};
        Totals x86{};
        for (Count i=0;i<n;++i) {
            test(Architecture::arm64,i,interpreter,storage,arm);
            test(Architecture::x86_64,i,interpreter,storage,x86);
        }
        check(arm.digest==x86.digest);
        show(arm,n,"arm64",argv[2]);
        show(x86,n,"x86_64",argv[2]);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
