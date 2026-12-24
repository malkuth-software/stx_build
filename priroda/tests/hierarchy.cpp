#include <stx_priroda/flow.hpp>
#include <stx_priroda/hierarchy.hpp>
#include "frame_oracle.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace {
using namespace stx_priroda;
using hierarchy::Record;
using hierarchy::Solution;

void require(const bool ok,const char* message) {
    if (!ok) throw std::logic_error(message);
}

[[nodiscard]] bool same(const Pressure a,const Pressure b) {
    const bool result=a.integer==b.integer && a.vector==b.vector && a.unresolved==b.unresolved;
    return result;
}

[[nodiscard]] bool fixed(const Kind kind) {
    const bool result=kind==Kind::cut || kind==Kind::fixed_call || kind==Kind::marker ||
                      kind==Kind::branch || kind==Kind::opaque;
    return result;
}

[[nodiscard]] bool ordered(const Kind kind) {
    const bool result=kind==Kind::ordered_call || kind==Kind::external_call;
    return result;
}

[[nodiscard]] bool conflict(const Kind kind) {
    const bool result=kind!=Kind::compute && kind!=Kind::decision && kind!=Kind::multiply;
    return result;
}

[[nodiscard]] Count begin(const Tape& tape,const Count i) {
    if (!i) return 0U;
    return tape.code.at(i-1U).inputs_end;
}

void inspect(const Program& original,const Solution& plan,const Function id) {
    const Record& result=plan.records.at(id.index);
    const Program& next=plan.program;
    const Tape& a=original.trace(id);
    const Tape& b=next.trace(id);
    const Count n=static_cast<Count>(a.code.size());
    const Count args=static_cast<Count>(a.parameters.size());
    require(a.parameters==b.parameters && n==b.code.size() && a.exports.size()==b.exports.size(),"shape");
    std::vector<Count> names(args+n,constant.id);
    for (Count i=0;i<args;++i) names[i]=i;
    for (Count i=0;i<n;++i) {
        const Count prior=result.order.empty()?i:result.order.at(i).index;
        require(prior<n && names[args+prior]==constant.id,"duplicate");
        names[args+prior]=args+i;
        const Operation& x=a.code[prior];
        const Operation& y=b.code[i];
        require(x.kind==y.kind && x.bank==y.bank,"service changed");
        const Count source=begin(a,prior);
        const Count target=begin(b,i);
        require(x.inputs_end-source==y.inputs_end-target,"arity");
        for (Count k=0;k<x.inputs_end-source;++k) {
            const Count old=a.operands.at(source+k).id;
            const Count now=b.operands.at(target+k).id;
            require(old==constant.id?now==constant.id:names.at(old)==now && now!=constant.id,"operand");
        }
    }
    for (Count i=0;i<a.exports.size();++i)
        require(names.at(a.exports[i].id)==b.exports[i].id,"export");
    for (const Binding x : original.bindings(id)) {
        bool found=false;
        for (const Binding y : next.bindings(id)) {
            if (y.call.index+args==names.at(x.call.index+args)) {
                require(y.callee.index==x.callee.index,"callee changed");
                found=true;
            }
        }
        require(found,"missing callee");
    }
    for (Count i=0;i<n;++i) {
        for (Count j=i+1U;j<n;++j) {
            const Kind x=a.code[i].kind;
            const Kind y=a.code[j].kind;
            const bool memory=(x==Kind::store && (y==Kind::store || y==Kind::load)) ||
                              (x==Kind::load && y==Kind::store);
            if (memory || fixed(x) || fixed(y) || (ordered(x)&&conflict(y)) || (ordered(y)&&conflict(x)))
                require(names[args+i]<names[args+j],"crossed effect");
        }
    }
    require(result.selected.elapsed<=result.regions.elapsed &&
            result.regions.elapsed<=result.micro.elapsed && result.micro.elapsed<=result.inherited.elapsed &&
            result.inherited.elapsed<=result.original.elapsed,"time regression");
    const hierarchy::Expansion before=hierarchy::expand(original,id,100000U);
    const hierarchy::Expansion after=hierarchy::expand(next,id,100000U);
    require(before.finish==result.original.elapsed && after.finish==result.selected.elapsed,"expanded time");
    require(before.waits==result.waits_before && after.waits==result.waits_after,"expanded wait");
    require(before.invocations==after.invocations && before.operations==after.operations &&
            after.invocations==original.cost(id).invocations,"expanded count");
    require(same(before.peak,result.original.peak) && same(after.peak,result.selected.peak),"expanded peak");
    require(after.peak.integer<=before.peak.integer && after.peak.vector<=before.peak.vector &&
            after.peak.unresolved<=before.peak.unresolved,"pressure regression");
}

void diamond(const char* file,const Architecture arch) {
    Document input=read_flow(file,arch);
    const Solution answer=hierarchy::solve(input.program);
    require(answer.records.size()==5U,"body count");
    for (Count i=0;i<answer.records.size();++i) inspect(input.program,answer,Function{i});
    const Record& leaf=answer.records[0];
    const Record& parent=answer.records[1];
    const Record& root=answer.records[4];
    require(leaf.original.elapsed==17U && leaf.selected.elapsed==12U && leaf.leaves.committed,"leaf");
    require(parent.inherited.elapsed==31U && parent.call_moves==1U,"macro placement");
    require(root.depth==4U && root.original.elapsed==137U,"root depth");
    require(root.selected.elapsed==(arch==Architecture::arm64?103U:101U),"root price");
    require(root.selected.peak.integer==5U,"root nested peak");
    require(root.minimum.elapsed==root.selected.elapsed && root.minimum.peak.integer==5U,
            "root optimality certificate");
    input.program.select(Function{4U});
    require(input.program.visits(Function{0})==4U,"shared leaf");
    Tick recovered=0;
    for (Count i=0;i<answer.records.size();++i) {
        const Record& r=answer.records[i];
        recovered+=input.program.visits(Function{i})*(r.inherited.elapsed-r.selected.elapsed);
    }
    require(recovered==root.original.elapsed-root.selected.elapsed,"no double charge");
}

struct Source {
    std::uint64_t value=9371719U;
    [[nodiscard]] Count pick(const Count extent) noexcept {
        value=value*6364136223846793005ULL+1442695040888963407ULL;
        const Count result=static_cast<Count>(((value>>32U)*extent)>>32U);
        return result;
    }
};

void chain() {
    Program input(Architecture::arm64);
    constexpr Count depth=5000;
    for (Count index=0;index<depth;++index) {
        Tape tape{};
        tape.parameters={Bank::integer};
        const std::array<Value,1> args{Value{0U}};
        const Value result=tape.append(index?Kind::fixed_call:Kind::compute,Bank::integer,1U,args);
        tape.exports={result};
        const Binding edge{Site{0U},Function{index?index-1U:0U}};
        const std::span<const Binding> children(&edge,index?1U:0U);
        const Function added=input.add(Contract{1U,Bank::integer,Effects::ordered},std::move(tape),children);
        require(added.index==index,"child index");
    }
    const Solution settled=hierarchy::solve(input);
    const Function root{depth-1U};
    require(settled.records.back().depth==depth && settled.records.back().selected.elapsed==depth,"deep recursion");
    inspect(input,settled,root);
    bool refused=false;
    try {
        const hierarchy::Expansion invalid=hierarchy::expand(input,root,depth-1U);
        static_cast<void>(invalid);
    } catch (const std::length_error&) {
        refused=true;
    }
    require(refused,"bounded replay");
}

void frame_chain(const Architecture arch) {
    Program graph(arch);
    const Budget b=budget(arch);
    // All parent values are needed again after the call. A second
    // invocation makes the two launch boundaries independent.
    for (Count layer=0;layer<4U;++layer) {
        Tape tape{};
        tape.parameters.assign(b.integer_values,Bank::integer);
        tape.parameters.insert(tape.parameters.end(),b.vector_values,Bank::vector);
        std::vector<Value> inputs(tape.parameters.size(),constant);
        std::array<Binding,2> children{};
        const Count copies=layer?2U:0U;
        for (Count i=0;i<copies;++i) {
            const Value token=tape.append(Kind::fixed_call,Bank::none,1U,inputs);
            static_cast<void>(token);
            children[i]=Binding{Site{i},Function{layer-1U}};
        }
        for (Count i=0;i<inputs.size();++i) inputs[i]=Value{i};
        const Value token=tape.append(Kind::compute,Bank::none,2U,inputs);
        static_cast<void>(token);
        const Contract c{layer+1U,Bank::none,Effects::ordered};
        const std::span<const Binding> used(children.data(),copies);
        const Function id=graph.add(c,std::move(tape),used);
        require(id.index==layer,"missing parent");
    }
    const Solution selected=hierarchy::solve(graph,{},hierarchy::Storage::save_across_calls);
    const hierarchy::Frames& f=selected.records.back().selected.frames;
    require(f.integer_pairs==14U*b.integer_values && f.vector_pairs==14U*b.vector_values,"pair count");
    frame_oracle::verify(graph,selected);
    inspect(graph,selected,Function{3U});
    bool invalid=false;
    try {
        const Solution wrong=hierarchy::solve(graph,{},static_cast<hierarchy::Storage>(88U));
        static_cast<void>(wrong);
    } catch (const std::invalid_argument&) {
        invalid=true;
    }
    require(invalid,"invalid frame policy");
}

void generated() {
    Source rng{};
    constexpr std::array<Kind,14> kinds{Kind::compute,Kind::load,Kind::store,Kind::multiply,Kind::divide,
        Kind::compute,Kind::decision,Kind::load,Kind::external_call,Kind::compute,Kind::branch,Kind::cut,
        Kind::marker,Kind::opaque};
    for (Count trial=0;trial<2000U;++trial) {
        const Architecture arch=trial%2U?Architecture::arm64:Architecture::x86_64;
        Program graph(arch);
        for (Count child=0;child<5U;++child) {
            Tape tape{};
            tape.parameters={Bank::integer,Bank::integer};
            std::vector<Binding> links{};
            std::vector<Value> ids{Value{0U},Value{1U}};
            const Count n=2U+rng.pick(trial%25U?22U:90U);
            for (Count i=0;i<n;++i) {
                const Count bound=static_cast<Count>(ids.size());
                const std::array<Value,2> uses{ids[rng.pick(bound)],ids[rng.pick(bound)]};
                Kind kind=kinds[rng.pick(14U)];
                if (child && i==n/2U) {
                    kind=Kind::ordered_call;
                    links.push_back(Binding{Site{i},Function{child-1U}});
                }
                const bool no_value=kind==Kind::store || kind==Kind::cut || kind==Kind::branch;
                const Bank type=no_value?Bank::none:Bank::integer;
                const Count cost=kind==Kind::marker || kind==Kind::cut?0U:1U+rng.pick(14U);
                const Value made=tape.append(kind,type,cost,uses);
                if (!no_value) ids.push_back(made);
            }
            tape.exports.push_back(ids.back());
            const Contract contract{child+1U,Bank::integer,Effects::ordered};
            const Function added=graph.add(contract,std::move(tape),links);
            require(added.index==child,"binding order");
        }
        const Solution solution=hierarchy::solve(graph);
        frame_oracle::verify(graph,solution);
        for (Count i=0;i<graph.size();++i) inspect(graph,solution,Function{i});
        const Solution backed=hierarchy::solve(graph,{},hierarchy::Storage::save_across_calls);
        frame_oracle::verify(graph,backed);
        for (Count i=0;i<graph.size();++i) inspect(graph,backed,Function{i});
    }
}
}

int main(const int argc,char** argv) {
    if (argc!=2) return 2;
    try {
        diamond(argv[1],Architecture::arm64);
        diamond(argv[1],Architecture::x86_64);
        chain();
        frame_chain(Architecture::arm64);
        frame_chain(Architecture::x86_64);
        generated();
        std::puts("4-level diamond, depth 5000, 10000 generated bodies checked");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
