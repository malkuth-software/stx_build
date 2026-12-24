// Check the materialized version, independently of dispatch priorities,
// proxy groups and the estimates used during proposal. Failure prevents
// release of the whole Solution. Inputs are owned by distinct Programs.
#include "regions.hpp"
#include <algorithm>
#include <stdexcept>

namespace stx_priroda::hierarchy::detail {
namespace {
void require(const bool valid) {
    if (!valid) throw std::logic_error("unsafe schedule or value renaming");
}

// In source order, remember the greatest new position (plus one) of
// each class that a later operation must stay behind. This is the
// linear counterpart of checking every crossed pair in Priroda.Order.
struct Boundaries {
    Count all{};
    Count fixed{};
    Count effects{};
    Count ordered{};
    Count accesses{};
    Count writes{};
    bool read_only{true};

    void check(const Kind kind,const bool child_writes,const Count position) {
        const bool pinned=!movable(kind);
        const bool serial=kind==Kind::ordered_call || kind==Kind::external_call;
        const bool effect=!arithmetic(kind);
        const bool write=pinned || serial || kind==Kind::store || child_writes;
        const bool access=write || kind==Kind::load || kind==Kind::call;
        Count earliest=pinned?all:fixed;
        if (effect) earliest=std::max(earliest,ordered);
        if (serial) earliest=std::max(earliest,effects);
        if (write) earliest=std::max(earliest,accesses);
        if (access) earliest=std::max(earliest,writes);
        require(position>=earliest);
        const Count end=position+1U;
        all=std::max(all,end);
        if (pinned) fixed=end;
        if (effect) effects=std::max(effects,end);
        if (serial) ordered=end;
        if (access) accesses=std::max(accesses,end);
        if (write) writes=end;
        read_only&=!write;
    }
};

[[nodiscard]] Count mapped(const Value value,const Count args,const std::vector<Placement>& inverse) {
    if (value.id==constant.id || value.id<args) return value.id;
    const Count result=args+inverse.at(value.id-args).site.index;
    return result;
}

[[nodiscard]] Tick overhead(const Program& program,const Operation& operation,const Function callee) {
    if (callee.index==constant.id) return operation.charge;
    const Tick price=program.cost(callee).local.finish;
    require(price<=operation.charge);
    const Tick amount=operation.charge-price;
    return amount;
}

void index(const std::span<const Site> order,const Count size,const std::span<const Binding> links,
           std::vector<Placement>& inverse) {
    require(order.empty() || order.size()==size);
    inverse.assign(size,Placement{});
    for (Count k=0U;k<size;++k) {
        const Count old=order.empty()?k:order[k].index;
        require(old<size && inverse[old].site.index==constant.id);
        inverse[old].site=Site{k};
    }
    for (const Binding b : links) {
        const Count k=b.call.index;
        require(k<size);
        const Count old=order.empty()?k:order[k].index;
        require(inverse[old].callee.index==constant.id);
        inverse[old].callee=b.callee;
    }
}
} // namespace

void validate(const Program& original,const Solution& selected,const Function id,
              std::vector<Placement>& inverse) {
    const Program& result=selected.program;
    const Record& info=selected.records.at(id.index);
    const Tape& first=original.trace(id);
    const Tape& last=result.trace(id);
    const Contract a=original.contract(id);
    const Contract b=result.contract(id);
    require(a.identity==b.identity && a.result==b.result && a.effects==b.effects);
    require(first.parameters==last.parameters && first.exports.size()==last.exports.size());
    require(first.code.size()==last.code.size() && first.operands.size()==last.operands.size());
    const Count size=static_cast<Count>(first.code.size());
    const Count args=static_cast<Count>(first.parameters.size());
    const std::span<const Binding> links=original.bindings(id);
    require(links.size()==result.bindings(id).size());
    index(info.order,size,result.bindings(id),inverse);
    Count next=0U;
    Boundaries bounds{};
    for (Count i=0U;i<size;++i) {
        const Count k=inverse[i].site.index;
        const Operation& before=first.code[i];
        const Operation& after=last.code[k];
        require(before.kind==after.kind && before.bank==after.bank);
        Function callee{constant.id};
        if (next<links.size() && links[next].call.index==i) {
            callee=links[next].callee;
            require(callee.index<id.index);
            ++next;
        }
        require(callee.index==inverse[i].callee.index);
        require(overhead(original,before,callee)==overhead(result,after,callee));
        const bool writes=callee.index!=constant.id && !selected.records[callee.index].read_only;
        bounds.check(before.kind,writes,k);
        const Count origin=begin(first,i);
        const Count target=begin(last,k);
        const Count length=before.inputs_end-origin;
        require(after.inputs_end-target==length);
        for (Count j=0;j<length;++j) {
            const Count v=mapped(first.operands[origin+j],args,inverse);
            require(v==last.operands[target+j].id && (v==constant.id || v<args+k));
        }
    }
    require(next==links.size() && bounds.read_only==info.read_only);
    for (Count j=0;j<first.exports.size();++j)
        require(mapped(first.exports[j],args,inverse)==last.exports[j].id);
}
} // namespace stx_priroda::hierarchy::detail
