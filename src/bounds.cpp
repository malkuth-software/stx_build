#include "regions.hpp"
#include <algorithm>
#include <functional>

namespace stx_priroda::hierarchy::detail {
namespace {
struct Tail {
    Tick time{};
    Kind kind{};
};

struct Longer {
    [[nodiscard]] bool operator()(const Tail a,const Tail b) const noexcept {
        const bool greater=a.time>b.time;
        return greater;
    }
};

// Delete the serial call intervals from time and relax dependencies
// incident on them. No ordinary service can occupy such an interval.
// A positive-latency issuer must have finished before a drain, so even
// after deletion no two sides charge the same earlier launch tick.
[[nodiscard]] Tick ordinary(const Tape& tape,const Count first,const Count end,const Budget limits,
                            std::vector<Tick>& delay,std::vector<Tail>& keys) {
    if (end==first) return 0U;
    const Count args=static_cast<Count>(tape.parameters.size());
    keys.clear();
    for (Count n=end;n>first;--n) {
        const Count i=n-1U;
        const Operation& op=tape.code[i];
        if (drain(op.kind)) continue;
        const Tick tail=op.charge+delay[i];
        for (Count j=begin(tape,i);j<op.inputs_end;++j) {
            const Count id=tape.operands[j].id;
            if (id==constant.id || id<args+first) continue;
            Tick& required=delay[id-args];
            required=std::max(required,tail);
        }
        if (op.kind!=Kind::marker) keys.push_back(Tail{tail,op.kind});
    }
    std::sort(keys.begin(),keys.end(),Longer{});
    Tick finish=0;
    Count total=0;
    Count memory=0;
    Count heavy=0;
    Count stores=0;
    for (const Tail key : keys) {
        // At least one of the first k operations starts at tick
        // floor((k-1)/capacity) or later. Each still needs >= key.time.
        Count release=total/limits.issue;
        ++total;
        if (key.kind==Kind::load || key.kind==Kind::store) {
            release=std::max(release,memory/limits.memory);
            ++memory;
        }
        if (key.kind==Kind::store) {
            release=std::max(release,stores);
            ++stores;
        }
        if (key.kind==Kind::multiply || key.kind==Kind::divide) {
            release=std::max(release,heavy);
            ++heavy;
        }
        finish=std::max(finish,key.time+release);
    }
    return finish;
}
}

Price bound(const Program& input,const Function id,const std::vector<Record>& children) {
    const Tape& tape=input.trace(id);
    const Encoder& index=input.body(id);
    const Budget limits=budget(input.architecture());
    const Count n=static_cast<Count>(tape.code.size());
    const Count args=static_cast<Count>(tape.parameters.size());
    const std::span<const Binding> calls=input.bindings(id);
    Price floor{};
    floor.peak=peak(index.live(Gap{0U}),index.live(Gap{n}));
    std::vector<Tick> delay(n,0U);
    std::vector<Tail> keys{};
    keys.reserve(n);
    std::vector<unsigned char> used{};
    if (!calls.empty()) {
        used.assign(n,0U);
        for (const Value v : tape.operands)
            if (v.id>=args && v.id!=constant.id) used[v.id-args]=1U;
        for (const Value v : tape.exports)
            if (v.id>=args) used[v.id-args]=1U;
    }
    Count first=0;
    Count next=0;
    for (Count i=0;i<n;++i) {
        const Operation& op=tape.code[i];
        if (!drain(op.kind)) continue;
        const bool hard=!movable(op.kind);
        Tick price=op.charge;
        if (next<calls.size() && calls[next].call.index==i) {
            const Record& child=children.at(calls[next].callee.index);
            price-=child.original.elapsed;
            price+=child.minimum.elapsed;
            Pressure through{};
            if (hard) {
                through=index.live(Gap{i+1U});
                if (used[i]) decrement(through,op.bank);
            }
            floor.peak=peak(floor.peak,add(through,child.minimum.peak));
            ++next;
        }
        floor.elapsed+=price;
        if (hard) {
            floor.elapsed+=ordinary(tape,first,i,limits,delay,keys);
            first=i+1U;
            floor.peak=peak(floor.peak,index.live(Gap{i}));
            floor.peak=peak(floor.peak,index.live(Gap{first}));
        }
    }
    floor.elapsed+=ordinary(tape,first,n,limits,delay,keys);
    return floor;
}
} // namespace stx_priroda::hierarchy::detail
