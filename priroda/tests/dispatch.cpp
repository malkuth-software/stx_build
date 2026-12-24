#include <stx_priroda/dispatch.hpp>
#include <stx_priroda/flow.hpp>
#include <array>
#include <cstdio>
#include <exception>
#include <stdexcept>

namespace {
using namespace stx_priroda;
using namespace stx_priroda::dispatch;

void require(const bool condition) {
    if (!condition) throw std::logic_error("dispatch regression");
}

[[nodiscard]] Order checked(const Scene& scene,const Architecture arch,const Entry& entry={}) {
    const Result result=scene.schedule(arch,Policy::slack,entry);
    require(std::holds_alternative<Order>(result));
    const Order order=std::get<Order>(result);
    return order;
}

void original(const char* path) {
    for (const Architecture arch : {Architecture::arm64,Architecture::x86_64}) {
        const Document doc=read_flow(path,arch);
        const Tape& input=doc.program.trace(Function{0});
        Scene scene{};
        require(std::holds_alternative<std::monostate>(scene.prepare(input)));
        const Order order=checked(scene,arch);
        require(order.finish==(arch==Architecture::arm64?36U:35U));
        require(order.peak.integer==5U && order.peak.vector==0U);
        require(order.length==19U);
        require(input.code[order.sites[9].index].kind==Kind::multiply);
        const Result plain=scene.schedule(arch,Policy::longest);
        require(std::get<Order>(plain).finish==order.finish && std::get<Order>(plain).peak.integer==6U);
        const Entry occupied{.carried=Pressure{1U,0U,0U}};
        const Order nested=checked(scene,arch,occupied);
        require(nested.peak.integer==6U && nested.finish==order.finish);
    }
}

void timing() {
    Tape input{};
    input.parameters={Bank::integer,Bank::integer};
    const std::array<Value,2> twice{Value{0U},Value{0U}};
    const std::array<Value,1> other{Value{1U}};
    const Value a=input.append(Kind::load,Bank::integer,8U,twice);
    const Value b=input.append(Kind::load,Bank::integer,8U,other);
    const std::array<Value,3> combine{a,b,constant};
    const Value mixed=input.append(Kind::compute,Bank::vector,1U,combine);
    input.exports={mixed,Value{0U}};
    Scene scene{};
    require(std::holds_alternative<std::monostate>(scene.prepare(input)));
    input=Tape{};
    Entry entry{};
    entry.ready[0]=5U;
    entry.carried=Pressure{3U,3U,0U};
    const Result result=scene.schedule(Architecture::x86_64,Policy::longest,entry);
    const Order& order=std::get<Order>(result);
    require(order.sites[0].index==1U && order.sites[1].index==0U);
    require(order.finish==14U && order.peak.integer==6U && order.peak.vector==4U);
    entry.carried.vector=4U;
    require(std::get<Failure>(scene.schedule(Architecture::x86_64,Policy::slack,entry))==Failure::storage);
    entry.ready[0]=maximum_delay+1U;
    require(std::get<Failure>(scene.schedule(Architecture::arm64,Policy::slack,entry))==Failure::duration);
}

void memory() {
    Tape tape{};
    tape.parameters={Bank::integer};
    const std::array<Value,1> first{Value{0U}};
    const Value a=tape.append(Kind::load,Bank::integer,8U,first);
    const Value b=tape.append(Kind::load,Bank::integer,8U,first);
    const Value stored=tape.append(Kind::store,Bank::none,2U,first);
    const Value later=tape.append(Kind::load,Bank::vector,8U,first);
    const std::array<Value,3> inputs{later,a,b};
    const Value product=tape.append(Kind::multiply,Bank::vector,3U,inputs);
    tape.exports={product};
    Scene scene{};
    require(std::holds_alternative<std::monostate>(scene.prepare(tape)));
    for (const Architecture arch : {Architecture::arm64,Architecture::x86_64}) {
        const Order order=checked(scene,arch);
        require(order.finish==(arch==Architecture::arm64?22U:21U));
        require(order.sites[2].index==2U && order.sites[3].index==3U);
    }
    tape.exports={stored};
    require(std::get<Failure>(scene.prepare(tape))==Failure::operand);
    require(std::get<Failure>(scene.schedule(Architecture::arm64,Policy::slack))==Failure::unprepared);
}

void boundaries() {
    Scene scene{};
    Tape tape{};
    require(std::get<Failure>(scene.prepare(tape))==Failure::extent);
    tape.parameters.assign(input_capacity,Bank::integer);
    Value last{input_capacity-1U};
    for (Count i=0;i<capacity;++i) {
        const std::array<Value,1> prior{last};
        last=tape.append(Kind::compute,Bank::integer,maximum_delay,prior);
    }
    tape.exports.push_back(last);
    require(std::holds_alternative<std::monostate>(scene.prepare(tape)));
    Entry entry{};
    entry.ready[input_capacity-1U]=maximum_delay;
    const Order full=checked(scene,Architecture::x86_64,entry);
    require(full.finish==Tick{capacity+1U}*maximum_delay && full.peak.integer==1U);
    tape.code.front().kind=Kind::branch;
    require(std::get<Failure>(scene.prepare(tape))==Failure::unsupported);
    tape.code.front().kind=Kind::compute;
    tape.operands[0]=last;
    require(std::get<Failure>(scene.prepare(tape))==Failure::operand);
    tape.operands[0]=Value{0U};
    tape.code[0].bank=Bank::unknown;
    require(std::get<Failure>(scene.prepare(tape))==Failure::unsupported);
    tape.code[0].bank=Bank::integer;
    tape.code[0].charge=0U;
    require(std::get<Failure>(scene.prepare(tape))==Failure::duration);
    tape.code.push_back(Operation{});
    require(std::get<Failure>(scene.prepare(tape))==Failure::extent);
}
}

int main(const int argc,char** argv) {
    if (argc!=2) return 2;
    try {
        original(argv[1]);
        timing();
        memory();
        boundaries();
        std::puts("dispatch checks passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
