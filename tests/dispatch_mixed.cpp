// Differential checks on the rest of the small scene domain. These do not
// contribute to the published recovery rates.
#include <stx_priroda/dispatch.hpp>
#include <array>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace stx_priroda;
using namespace stx_priroda::dispatch;
constexpr Count values=capacity+input_capacity;

void require(const bool value) {
    if (!value) throw std::logic_error("mixed dispatch mismatch");
}

struct Source {
    std::uint64_t seed=417251U;
    [[nodiscard]] Count next(const Count count) noexcept {
        seed=seed*6364136223846793005ULL+1442695040888963407ULL;
        const Count result=static_cast<Count>(((seed>>32U)*count)>>32U);
        return result;
    }
};

void generate(Tape& tape,Source& source,const Count n,const bool vectors) {
    constexpr std::array<Kind,8> choices{Kind::load,Kind::store,Kind::compute,Kind::multiply,
                                         Kind::divide,Kind::decision,Kind::compute,Kind::load};
    tape.parameters.clear();
    tape.code.clear();
    tape.operands.clear();
    tape.exports.clear();
    const Count count=source.next(5U)+1U;
    std::array<Value,values> ids{};
    Count live=0;
    for (Count i=0;i<count;++i) {
        tape.parameters.push_back(vectors && source.next(3U)==0U?Bank::vector:Bank::integer);
        ids[live]=Value{i};
        ++live;
    }
    for (Count i=0;i<n;++i) {
        const Kind kind=choices[source.next(8U)];
        const Count arity=source.next(4U);
        std::array<Value,3> input{};
        for (Count k=0;k<arity;++k) input[k]=source.next(5U)==0U?constant:ids[source.next(live)];
        const Bank produced=vectors && source.next(2U)?Bank::vector:Bank::integer;
        const Bank bank=kind==Kind::store?Bank::none:produced;
        const Count charge=source.next(31U)+1U;
        const std::span<const Value> reads(input.data(),arity);
        const Value id=tape.append(kind,bank,charge,reads);
        if (bank!=Bank::none) {
            ids[live]=id;
            ++live;
        }
    }
    tape.exports.push_back(ids[live-1U]);
    tape.exports.push_back(ids[source.next(live)]);
}

void verify(const Tape& input,Tape& output,const Order& order,const Architecture arch) {
    require(order.length==input.code.size());
    output.parameters=input.parameters;
    output.code.clear();
    output.operands.clear();
    output.exports.clear();
    const Count args=static_cast<Count>(input.parameters.size());
    std::array<Value,values> names{};
    names.fill(constant);
    for (Count i=0;i<args;++i) names[i]=Value{i};
    std::array<Count,capacity> rank{};
    for (Count step=0;step<order.length;++step) {
        const Count site=order.sites[step].index;
        require(site<order.length && names[args+site].id==constant.id);
        rank[site]=step;
        const Operation& op=input.code[site];
        const Count first=site==0U?0U:input.code[site-1U].inputs_end;
        std::array<Value,3> mapped{};
        for (Count i=first;i<op.inputs_end;++i) {
            const Value arg=input.operands[i];
            const Value value=arg.id==constant.id?constant:names.at(arg.id);
            require(arg.id==constant.id || value.id!=constant.id);
            mapped.at(i-first)=value;
        }
        const std::span<const Value> reads(mapped.data(),op.inputs_end-first);
        names[args+site]=output.append(op.kind,op.bank,op.charge,reads);
    }
    for (const Value value : input.exports) output.exports.push_back(names.at(value.id));
    for (Count i=0;i<order.length;++i) {
        const Kind a=input.code[i].kind;
        if (a!=Kind::store && a!=Kind::load) continue;
        for (Count j=i+1U;j<order.length;++j) {
            const Kind b=input.code[j].kind;
            if (b==Kind::store || (a==Kind::store && b==Kind::load)) require(rank[i]<rank[j]);
        }
    }
    const Encoder reference(output,arch);
    const Summary check=reference.summary();
    const Budget cap=budget(arch);
    require(order.finish==check.finish && check.peak.integer==order.peak.integer &&
            check.peak.vector==order.peak.vector && order.peak.integer<=cap.integer_values &&
            order.peak.vector<=cap.vector_values);
}
}

int main() {
    try {
        Source source{};
        Scene scene{};
        Tape tape{};
        Tape output{};
        Count complete=0;
        for (Count i=0;i<11600U;++i) {
            generate(tape,source,1U+i%capacity,(i&1U)!=0U);
            const Validation accepted=scene.prepare(tape);
            require(std::holds_alternative<std::monostate>(accepted));
            for (const Architecture arch : {Architecture::arm64,Architecture::x86_64}) {
                for (const Policy policy : {Policy::longest,Policy::conserve,Policy::slack}) {
                    const Result result=scene.schedule(arch,policy);
                    if (const Order* order=std::get_if<Order>(&result)) {
                        verify(tape,output,*order,arch);
                        ++complete;
                    } else {
                        require(std::get<Failure>(result)==Failure::storage);
                    }
                }
            }
        }
        require(complete>30000U);
        std::printf("%u of 69600 mixed proposals complete and verified\n",complete);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
