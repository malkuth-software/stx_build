#include <stx_priroda/program.hpp>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace {
using namespace stx_priroda;

void require(const bool pass, const char* message) {
    if (!pass) throw std::logic_error(message);
}

[[nodiscard]] Tape helper(const Tick transport) {
    Tape body{};
    body.parameters = {Bank::integer};
    const std::array<Value,1> argument{Value{0}};
    const Value result=body.append(Kind::load,Bank::integer,transport,argument);
    body.exports.push_back(result);
    return body;
}

[[nodiscard]] Function twice(Program& program, const Function first_id, const Function second_id,
                             const Contract contract) {
    Tape body{};
    body.parameters = {Bank::integer};
    const std::array<Value,1> argument{Value{0}};
    const Value first=body.append(Kind::call,Bank::integer,1U,argument);
    const Value second=body.append(Kind::call,Bank::integer,1U,argument);
    const std::array<Value,2> addends{first,second};
    const Value combined=body.append(Kind::compute,Bank::integer,1U,addends);
    body.exports.push_back(combined);
    const std::array<Binding,2> references{Binding{Site{0},first_id},Binding{Site{1},second_id}};
    const Function id=program.add(contract,std::move(body),references);
    return id;
}

void diamond(const Architecture arch) {
    Program graph(arch);
    const Contract term{1U,Bank::integer,Effects::independent};
    const Contract pair{2U,Bank::integer,Effects::independent};
    const Contract root_contract{3U,Bank::integer,Effects::ordered};
    const Function a=graph.add(term,helper(8U),{});
    const Function l=twice(graph,a,a,pair);
    const Function r=twice(graph,a,a,pair);
    const Function main=twice(graph,l,r,root_contract);
    graph.select(main);
    const Function reduced=graph.add(term,helper(3U),{});
    const Function wrong=graph.add(pair,helper(3U),{});
    require(graph.visits(a)==4U,"shared child");
    require(graph.visits(reduced)==0U,"unreachable version");
    const FunctionCost cost=graph.cost(main);
    require(cost.local.finish==41U && cost.invocations==7U,"parent total");
    require(cost.expanded.transport==32U && cost.expanded.transform==3U &&
            cost.expanded.call==6U,"no double charge");
    const Quote change=graph.substitute(a,reduced);
    const Price replacement=std::get<Price>(change);
    require(replacement.finish==21U && replacement.delta==-20,"version price");
    Program version(arch);
    const Function offered=version.add(term,helper(3U),{});
    require(std::get<Price>(graph.substitute(a,version,offered)).finish==21U,"external version");
    const Architecture other=arch==Architecture::arm64 ? Architecture::x86_64 : Architecture::arm64;
    Program other_book(other);
    const Function mismatch=other_book.add(term,helper(3U),{});
    require(std::get<Refusal>(graph.substitute(a,other_book,mismatch))==Refusal::incompatible,"ABI guard");
    require(std::get<Refusal>(graph.substitute(a,wrong))==Refusal::incompatible,"domain mismatch");
    require(std::get<Price>(graph.extend(a,Site{0},1U)).finish==45U,"extended child");
    const Function fresh_left=twice(graph,reduced,reduced,pair);
    const Function fresh_right=twice(graph,reduced,reduced,pair);
    const Function rebuilt=twice(graph,fresh_left,fresh_right,root_contract);
    require(graph.cost(rebuilt).local.finish==replacement.finish,"rebuilt equivalent");
    require(std::get<Refusal>(graph.move(l,Site{0},Gap{3}))==Refusal::consumer,"move past use");
    graph.select(rebuilt);
    require(graph.visits(a)==0U && graph.visits(reduced)==4U,"changed root");
}

void limits() {
    Program graph(Architecture::arm64);
    const Contract term{1U,Bank::integer,Effects::ordered};
    const Function a=graph.add(term,helper(5U),{});
    bool rejected=false;
    try {
        const Function illegal=twice(graph,a,a,term);
        static_cast<void>(illegal);
    } catch (const std::invalid_argument&) {
        rejected=true;
    }
    require(rejected,"ordered call rejected");
    Tape tape{};
    tape.parameters={Bank::integer};
    const std::array<Value,2> repeated{Value{0},Value{0}};
    const Value first=tape.append(Kind::compute,Bank::integer,1U,repeated);
    const Value second=tape.append(Kind::call,Bank::integer,2U,tape.operands);
    require(first.id==1U && second.id==2U && tape.operands.size()==4U,"aliased input");
    const Encoder index(tape,Architecture::arm64);
    require(std::get<Refusal>(index.edge(Site{1U},Site{0U},0U))==Refusal::backward_edge,"reversed");
    require(std::get<Refusal>(index.split(Gap{0U},maximum_charge+1U))==Refusal::invalid_charge,"overflow");
    require(std::get<Refusal>(index.move(Site{1U},Gap{3U}))==Refusal::range,"range");
    require(std::get<Price>(index.replace_piece(Gap{0U},7U)).finish==9U,"piece change");
    require(std::get<Price>(index.call_price(Site{1U},5U)).finish==6U,"call change");
    tape.operands.front()=Value{17};
    rejected=false;
    try {
        const Encoder invalid(tape,Architecture::arm64);
        static_cast<void>(invalid);
    } catch (const std::invalid_argument&) {
        rejected=true;
    }
    require(rejected,"malformed operand");
    Tape invalid{};
    rejected=false;
    try {
        const Value unusable=invalid.append(Kind::call,static_cast<Bank>(240U),1U,{});
        static_cast<void>(unusable);
    } catch (const std::invalid_argument&) {
        rejected=true;
    }
    require(rejected && invalid.code.empty(),"bank rejected before mutation");
    invalid.code.push_back(Operation{Kind::compute,static_cast<Bank>(5U),0U,1U});
    rejected=false;
    try {
        const Encoder invalid_index(invalid,Architecture::arm64);
        static_cast<void>(invalid_index);
    } catch (const std::invalid_argument&) {
        rejected=true;
    }
    require(rejected,"unknown bank in unreferenced result");
}
}

int main() {
    try {
        diamond(Architecture::arm64);
        diamond(Architecture::x86_64);
        limits();
        std::puts("diamond repriced and rebuilt 41 to 21 on both contracts");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
