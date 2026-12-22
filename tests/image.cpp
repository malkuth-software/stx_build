#include <stx_priroda/image.hpp>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace {
using namespace stx_priroda;

void demand(const bool condition) {
    if (!condition) throw std::logic_error("archive mismatch");
}

void check(const Architecture architecture) {
    Document original(architecture);
    Program& book=original.program;
    Tape inner{};
    inner.parameters={Bank::integer};
    const std::array<Value,1> argument{Value{0}};
    const Value a=inner.append(Kind::load,Bank::integer,8U,argument);
    const Value b=inner.append(Kind::compute,Bank::integer,1U,argument);
    const std::array<Value,2> addends{a,b};
    const Value sum=inner.append(Kind::compute,Bank::integer,1U,addends);
    inner.exports.push_back(sum);
    const Function leaf=book.add(Contract{7U,Bank::integer,Effects::independent},std::move(inner),{});
    original.labels.push_back("inner");
    Tape outer{};
    outer.parameters={Bank::integer};
    std::vector<Binding> bindings{};
    Value latest{0U};
    for (Count i=0;i<128U;++i) {
        const std::array<Value,1> used{latest};
        if (i%5U==2U) {
            latest=outer.append(Kind::call,Bank::integer,1U,argument);
            bindings.push_back(Binding{Site{i},leaf});
        } else if (i%9U==3U) {
            latest=outer.append(Kind::opaque,Bank::unknown,7U,used);
        } else {
            latest=outer.append(Kind::multiply,Bank::integer,3U,used);
        }
    }
    outer.exports.push_back(latest);
    const Function root=book.add(Contract{3U,Bank::integer,Effects::ordered},std::move(outer),bindings);
    original.labels.push_back("outer");
    Tape duplicate=book.trace(leaf);
    const Function second=book.add(Contract{99U,Bank::integer,Effects::independent},std::move(duplicate),{});
    original.labels.push_back("different_name");
    demand(book.representative(second).index==leaf.index && book.shapes()==2U);
    demand(book.cost(second).local.encoded_bytes==0U);
    book.select(root);
    std::vector<std::uint8_t> bytes{};
    Image::pack(original,bytes);
    Document cached=Image::open(bytes);
    cached.program.select(root);
    demand(cached.program.visits(leaf)==book.visits(leaf));
    demand(cached.program.representative(second).index==leaf.index);
    demand(std::get<Refusal>(cached.program.substitute(leaf,second))==Refusal::incompatible);
    const Encoder& x=book.body(root);
    const Encoder& y=cached.program.body(root);
    demand(y.summary().site_visits==0U);
    demand(x.summary().finish==y.summary().finish);
    demand(cached.labels==original.labels);
    for (Count i=0;i<128U;++i) {
        const Moment first=x.at(Site{i});
        const Moment other=y.at(Site{i});
        demand(first.balance==other.balance && first.bypass==other.bypass &&
               first.start==other.start && first.tail==other.tail && first.wait==other.wait &&
               first.finish==other.finish && first.cause==other.cause &&
               first.operand_source==other.operand_source);
        for (Count k=0;k<=128U;++k) {
            const Quote left=x.move(Site{i},Gap{k});
            const Quote right=y.move(Site{i},Gap{k});
            demand(left.index()==right.index());
            if (const Price* actual=std::get_if<Price>(&left)) {
                demand((*actual).finish==std::get<Price>(right).finish);
                const Pressure low=std::get<Pressure>(x.move_pressure(Site{i},Gap{k}));
                const Pressure high=std::get<Pressure>(y.move_pressure(Site{i},Gap{k}));
                demand(low.integer==high.integer && low.vector==high.vector && low.unresolved==high.unresolved);
            } else {
                demand(std::get<Refusal>(left)==std::get<Refusal>(right));
            }
        }
    }
    std::vector<std::uint8_t> repeated{};
    Image::pack(cached,repeated);
    demand(repeated==bytes);
    for (std::size_t i=0;i<bytes.size();i+=19U) {
        bytes[i]^=127U;
        bool rejected=false;
        try {
            const Document damaged=Image::open(bytes);
            static_cast<void>(damaged);
        } catch (const std::invalid_argument&) {
            rejected=true;
        }
        demand(rejected);
        bytes[i]^=127U;
    }
}
}

int main() {
    try {
        check(Architecture::arm64);
        check(Architecture::x86_64);
        std::puts("images reopened without retrace");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
