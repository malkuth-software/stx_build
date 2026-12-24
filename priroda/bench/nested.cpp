// Lift independent random leaves into two callers and a shared grandparent.
// The fixed top-level order permits an exact, independent composition bound.
#include "shuffle/cases.hpp"
#include <stx_priroda/hierarchy.hpp>
#include <array>
#include <charconv>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace stx_priroda;
using namespace shuffle_study;
using Time=std::chrono::steady_clock;

struct Totals {
    Tick elapsed_ns{};
    Tick before{};
    Tick after{};
    Tick bound{};
    Tick peak_and_time{};
    Tick optimum{};
    Tick anchor_moves{};
    Tick bodies{};
    Tick invocations{};
    Tick operations{};
    Tick local{};
    Tick inherited{};
};

void require(const bool ok) {
    if (!ok) throw std::logic_error("invalid hierarchical recovery");
}

// The two read-only scratch accesses do not touch the callee's inputs.
// An internal call can move to the front. The two loads can then overlap.
[[nodiscard]] Function wrapper(Program& graph,const Function child,const Count args,
                               const Count overhead,const Count delay) {
    Tape tape{};
    tape.parameters={Bank::integer};
    const std::array<Value,1> literal{constant};
    const Value a=tape.append(Kind::load,Bank::integer,delay,literal);
    const Count site=static_cast<Count>(tape.code.size());
    std::array<Value,input_limit> values{};
    values.fill(constant);
    values[0]=Value{0U};
    const std::span<const Value> input(values.data(),args);
    const Value term=tape.append(Kind::call,Bank::integer,overhead,input);
    const Value b=tape.append(Kind::load,Bank::integer,delay,literal);
    const std::array<Value,2> pair{a,b};
    const Value sum=tape.append(Kind::compute,Bank::integer,1U,pair);
    const std::array<Value,2> sources{sum,term};
    const Value result=tape.append(Kind::compute,Bank::integer,1U,sources);
    tape.exports={result};
    const std::array<Binding,1> edges{Binding{Site{site},child}};
    const Contract contract{2U+child.index,Bank::integer,Effects::independent};
    const Function id=graph.add(contract,std::move(tape),edges);
    return id;
}

[[nodiscard]] Function top(Program& graph,const Function child) {
    Tape tape{};
    tape.parameters={Bank::integer};
    const std::array<Value,1> args{Value{0U}};
    const Value a=tape.append(Kind::fixed_call,Bank::integer,1U,args);
    const std::array<Value,1> use{a};
    const Value b=tape.append(Kind::fixed_call,Bank::integer,1U,use);
    tape.exports={b};
    const std::array<Binding,2> edges{Binding{Site{0U},child},Binding{Site{1U},child}};
    const Contract contract{101U,Bank::integer,Effects::ordered};
    const Function id=graph.add(contract,std::move(tape),edges);
    return id;
}

void check(const Case& item,const Count sample,const Count machine,Totals& stats) {
    const Architecture arch=machine?Architecture::x86_64:Architecture::arm64;
    const Count extra=machine?0U:1U;
    const Count params=static_cast<Count>(item.scrambled.parameters.size());
    Program graph(arch);
    const Function leaf=graph.add(Contract{1U,Bank::integer,Effects::independent},item.scrambled,{});
    Function current=leaf;
    Tick expected=item.evidence[machine].bound;
    const Count levels=2U+(sample/strata)%4U;
    for (Count i=0;i<levels;++i) {
        const Count delay=2U+static_cast<Count>((item.geometry>>(i*5U))&15U);
        const Count overhead=1U+static_cast<Count>((item.geometry>>(i*5U+4U))&3U);
        current=wrapper(graph,current,i?1U:params,overhead,delay);
        expected+=delay+extra+2U+overhead;
    }
    const Function root=top(graph,current);
    expected=2U*(expected+1U);

    const Time::time_point t=Time::now();
    const hierarchy::Solution result=hierarchy::solve(graph);
    const std::chrono::nanoseconds elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(Time::now()-t);
    stats.elapsed_ns+=static_cast<Tick>(elapsed.count());
    const hierarchy::Record& row=result.records[root.index];
    const hierarchy::Expansion original=hierarchy::expand(graph,root,10000U);
    const hierarchy::Expansion replayed=hierarchy::expand(result.program,root,10000U);
    require(original.finish==row.original.elapsed && replayed.finish==row.selected.elapsed);
    require(original.waits==row.waits_before && replayed.waits==row.waits_after);
    require(replayed.peak.integer==row.selected.peak.integer && original.peak.integer==row.original.peak.integer);
    require(original.invocations==replayed.invocations && original.operations==replayed.operations);
    require(row.depth==levels+2U && original.invocations==2U*(levels+1U)+1U);
    require(row.original.elapsed>=row.selected.elapsed && row.selected.elapsed>=expected);
    require(row.minimum.elapsed==expected);
    graph.select(root);
    require(graph.visits(leaf)==2U);
    Tick sum=0;
    for (Count i=0;i<graph.size();++i) {
        const hierarchy::Record& body=result.records[i];
        const Tick diff=body.inherited.elapsed-body.selected.elapsed;
        sum+=graph.visits(Function{i})*diff;
        stats.anchor_moves+=body.call_moves;
    }
    require(sum==row.original.elapsed-row.selected.elapsed);
    const bool optimal=replayed.finish==expected && replayed.peak.integer<=budget(arch).integer_values;
    stats.optimum+=static_cast<Tick>(optimal);
    stats.peak_and_time+=static_cast<Tick>(optimal && replayed.peak.integer==params);
    stats.bodies+=graph.size();
    stats.invocations+=original.invocations;
    stats.operations+=original.operations;
    stats.before+=original.finish;
    stats.after+=replayed.finish;
    stats.bound+=expected;
    stats.local+=2U*(result.records[0].original.elapsed-result.records[0].selected.elapsed);
    stats.inherited+=sum;
}

int run(const int argc,char** argv) {
    if (argc!=2) return 2;
    const std::string_view token(argv[1]);
    const char* end=token.data()+token.size();
    Count size=0;
    const std::from_chars_result parsed=std::from_chars(token.data(),end,size);
    if (parsed.ec!=std::errc{} || parsed.ptr!=end || !size || size>1000000U || size%80U) return 2;
    Identities history(size);
    Generator samples(Population::certified,size,2026122307ULL,history);
    Case graph{};
    std::array<Totals,2> measured{};
    for (Count i=0;i<size;++i) {
        samples.next(i,graph);
        check(graph,i,0U,measured[0]);
        check(graph,i,1U,measured[1]);
    }
    for (Count k=0;k<2U;++k) {
        const Totals& r=measured[k];
        std::printf("{\"model\":\"%s\",\"graphs\":%u,\"bodies\":%" PRIu64 ",\"invocations\":%" PRIu64
                    ",\"expanded_ops\":%" PRIu64 ",\"time_bound\":%" PRIu64 ",\"joint_bound\":%" PRIu64
                    ",\"moves\":%" PRIu64 ",\"before\":%" PRIu64 ",\"after\":%" PRIu64
                    ",\"floor\":%" PRIu64 ",\"leaf_saving\":%" PRIu64 ",\"outer_saving\":%" PRIu64
                    ",\"solve_ns\":%" PRIu64 "}\n",
                    k?"x86_64":"arm64",size,r.bodies,r.invocations,r.operations,r.optimum,
                    r.peak_and_time,r.anchor_moves,r.before,r.after,r.bound,r.local,r.inherited-r.local,r.elapsed_ns);
    }
    return 0;
}
}

int main(const int argc,char** argv) {
    try {
        const int status=run(argc,argv);
        return status;
    } catch (const std::exception& e) {
        std::fprintf(stderr,"%s\n",e.what());
        return 1;
    }
}
