#include "cases.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <stdexcept>

namespace shuffle_study {
namespace {
using Wide = std::uint64_t;
constexpr Count sentinel=0xffffffffU;
constexpr Wide offset=0x9e3779b97f4a7c15ULL;

// SplitMix64. Draws for shuffling never perturb the proposal stream.
[[nodiscard]] Wide mix(Wide value) noexcept {
    value=(value^(value>>30U))*0xbf58476d1ce4e5b9ULL;
    value=(value^(value>>27U))*0x94d049bb133111ebULL;
    const Wide result=value^(value>>31U);
    return result;
}

[[nodiscard]] Task operation(Stream& stream,const bool first) noexcept {
    const Count pick=stream.choose(100U);
    if (pick<(first?55U:18U)) return Task{Kind::load,8U};
    if (pick<65U) return Task{Kind::compute,1U};
    if (pick<90U) return Task{Kind::multiply,3U};
    return Task{Kind::divide,12U};
}

struct Token {
    Count value{};
    Count available{};
};

[[nodiscard]] Count earliest(const std::array<Token,input_limit>& active,
                             const Count count,const Count excluded,Stream& random) noexcept {
    // Random rotation breaks equal dates. This generator has no tails
    // and never consults a result from the component under test.
    const Count offset_index=random.choose(count);
    Count first=sentinel;
    Count time=sentinel;
    for (Count k=0;k<count;++k) {
        const Count i=(k+offset_index)%count;
        if (i!=excluded && active[i].available<time) {
            first=i;
            time=active[i].available;
        }
    }
    return first;
}

[[nodiscard]] Count other(const Count n,const Count i,Stream& stream) noexcept {
    const Count candidate=stream.choose(n-1U);
    const Count result=candidate+static_cast<Count>(candidate>=i);
    return result;
}

void generate(Graph& g,const Count n,const Population group,Stream& stream) {
    // Each token is the current tip of one chain. Overwriting a token
    // consumes it. Reading another tip without merging creates a fork.
    // Every result reaches the final join. The open population can grow
    // its live set partway through a scene and can defer ready work.
    const bool planted=group==Population::certified;
    const Count width_limit=3U+stream.choose(std::min(6U,(n+1U)/2U)-2U);
    const Count base=planted?width_limit:2U+stream.choose(width_limit-1U);
    g.inputs=base;
    g.count=n;
    std::array<Token,input_limit> active{};
    Count count=base;
    for (Count i=0;i<base;++i) {
        Task& task=g.nodes[i];
        task=operation(stream,true);
        task.a=i;
        active[i]=Token{base+i,task.duration};
    }
    const Count crossing=25U+stream.choose(61U);
    for (Count i=base;i<n;++i) {
        const Count left=n-i;
        const bool force=left+1U==count;
        const bool join=force || (count>2U && stream.choose(9U)==0U);
        const bool grow=!planted && !join && count<width_limit && count<left && stream.choose(3U)==0U;
        const Count a=planted?earliest(active,count,sentinel,stream):stream.choose(count);
        const bool side=join || (count>1U && stream.choose(100U)<crossing);
        Task& task=g.nodes[i];
        task=operation(stream,false);
        const Token primary=active[a];
        task.a=primary.value;
        Count date=primary.available;
        Count b=sentinel;
        if (side) {
            b=planted && join?earliest(active,count,a,stream):other(count,a,stream);
            task.b=active[b].value;
            date=std::max(date,active[b].available);
        }
        const Token result{base+i,date+task.duration};
        if (grow) {
            active[count]=result;
            ++count;
        } else {
            active[a]=result;
            if (join) {
                --count;
                active[b]=active[count];
            }
        }
    }
    if (count!=1U || active[0].value!=base+n-1U) throw std::logic_error("lost graph tip");
}

[[nodiscard]] Count count_forks(const Graph& g) noexcept {
    std::array<Count,width+input_limit> uses{};
    for (Count i=0;i<g.count;++i) {
        const Task& task=g.nodes[i];
        ++uses[task.a];
        if (task.b!=none) ++uses[task.b];
    }
    Count forks=0;
    for (Count i=g.inputs;i<g.inputs+g.count;++i) forks+=static_cast<Count>(uses[i]>1U);
    return forks;
}

[[nodiscard]] bool permute(const Graph& g,Graph& out,Stream& stream) {
    out.inputs=g.inputs;
    out.count=g.count;
    std::array<Count,width+input_limit> map{};
    std::array<Count,width> needs{};
    std::array<Count,width> ready{};
    for (Count a=0;a<g.inputs;++a) map[a]=a;
    for (Count i=g.inputs;i>1U;--i) std::swap(map[i-1U],map[stream.choose(i)]);
    for (Count i=0;i<g.count;++i) {
        const Task& task=g.nodes[i];
        if (task.a>=g.inputs) needs[i]|=1U<<(task.a-g.inputs);
        if (task.b!=none && task.b>=g.inputs) needs[i]|=1U<<(task.b-g.inputs);
    }
    Count pending=(1U<<g.count)-1U;
    bool changed=false;
    for (Count i=0;i<g.count;++i) {
        Count choices=0;
        for (Count mask=pending;mask;mask&=mask-1U) {
            const Count id=static_cast<Count>(std::countr_zero(mask));
            ready[choices]=id;
            choices+=static_cast<Count>((needs[id]&pending)==0U);
        }
        if (!choices) throw std::logic_error("no continuation");
        const Count selected=ready[stream.choose(choices)];
        changed|=selected!=i;
        pending^=1U<<selected;
        Task task=g.nodes[selected];
        task.a=map[task.a];
        if (task.b!=none) task.b=map[task.b];
        out.nodes[i]=task;
        map[g.inputs+selected]=g.inputs+i;
    }
    return changed;
}
}

Wide Stream::draw() noexcept {
    state+=offset;
    const Wide number=mix(state);
    return number;
}

Count Stream::choose(const Count n) noexcept {
    const Wide bits=draw()>>32U;
    const Count number=static_cast<Count>((bits*n)>>32U);
    return number;
}

Wide identity(const Graph& graph) {
    // Reject equal signatures. Renumbering operations, swapping the two
    // parents or renaming parameters cannot create a new signature.
    // A collision discards an extra proposal, never admits a duplicate.
    std::array<Wide,width+input_limit> codes{};
    for (Count i=0;i<graph.count;++i) {
        const Task& node=graph.nodes[i];
        const Wide a=codes[node.a];
        const Wide b=node.b==none?offset:codes[node.b];
        const Wide x=mix(std::min(a,b)+offset);
        const Wide y=mix(std::max(a,b)+2U*offset);
        const Wide label=static_cast<Wide>(node.kind)+1U;
        codes[graph.inputs+i]=mix(x^std::rotl(y,13)^(label*offset));
    }
    const Wide result=mix(codes[graph.inputs+graph.count-1U]+graph.count);
    return result;
}

void to_tape(const Graph& g,Tape& tape) {
    tape.parameters.assign(g.inputs,Bank::integer);
    tape.code.resize(g.count);
    tape.operands.clear();
    tape.operands.reserve(width*2U);
    for (Count i=0;i<g.count;++i) {
        const Task& step=g.nodes[i];
        tape.operands.push_back(Value{step.a});
        if (step.b!=none) tape.operands.push_back(Value{step.b});
        tape.code[i]=Operation{step.kind,Bank::integer,static_cast<Count>(tape.operands.size()),step.duration};
    }
    tape.exports.assign(1U,Value{g.inputs+g.count-1U});
}

Generator::Generator(const Population population,const Count cases,const Wide seed,Identities& history)
    : group_(population), jobs_{seed}, shuffle_{mix(seed+offset)}, history_(history), limit_(cases) {
    if (cases==0U || cases>2000000U || cases%strata) throw std::invalid_argument("sample size");
}

Identities::Identities(const Count size) : room_(size) {
    if (!size || size>4100000U) throw std::invalid_argument("identity capacity");
    const Count slots=std::bit_ceil(2U*size);
    seen_.resize(slots,0U);
}

bool Identities::insert(const Wide code) {
    if (code==0U) return false;
    if (room_==0U || seen_.empty()) throw std::length_error("no identity storage");
    const std::size_t wrap=seen_.size()-1U;
    std::size_t index=static_cast<std::size_t>(code)&wrap;
    while (seen_[index]!=0U) {
        if (seen_[index]==code) return false;
        index=(index+1U)&wrap;
    }
    seen_[index]=code;
    --room_;
    return true;
}

void Generator::next(const Count number,Case& sample) {
    if (number!=produced_ || number>=limit_) throw std::out_of_range("generator position");
    const Count n=first_size+number%strata;
    const Order sequence=natural(n);
    Graph proposal{};
    Graph shuffled{};
    for (Count tries=0;tries<100000U;++tries) {
        ++stats_.proposals;
        generate(proposal,n,group_,jobs_);
        to_tape(proposal,sample.scrambled);
        bool tight=true;
        for (Count i=0;i<2U;++i) {
            const Architecture arch=i==0U?Architecture::arm64:Architecture::x86_64;
            Check& test=sample.evidence[i];
            test.witness=replay(sample.scrambled,sequence,arch);
            test.bound=lower(proposal,arch);
            if (test.witness.finish<test.bound || test.witness.peak>input_limit)
                throw std::logic_error("witness failed");
            tight&=test.witness.finish==test.bound && test.witness.peak==proposal.inputs;
        }
        sample.forks=count_forks(proposal);
        if (group_==Population::certified && (!tight || !sample.forks)) {
            ++stats_.discarded;
            continue;
        }
        const Wide code=identity(proposal);
        if (!history_.insert(code)) {
            ++stats_.duplicate;
            continue;
        }
        const bool changed=permute(proposal,shuffled,shuffle_);
        if (!changed) ++stats_.identity;
        if (identity(shuffled)!=code) throw std::logic_error("scramble changed dependencies");
        sample.geometry=code;
        stats_.digest=mix(stats_.digest+code);
        to_tape(shuffled,sample.scrambled);
        for (Count i=0;i<2U;++i) {
            const Architecture arch=i==0U?Architecture::arm64:Architecture::x86_64;
            Check& test=sample.evidence[i];
            test.input=replay(sample.scrambled,sequence,arch);
            if (test.input.finish<test.bound) throw std::logic_error("lower bound violated");
        }
        ++produced_;
        return;
    }
    throw std::length_error("insufficient distinct proposals");
}
} // namespace shuffle_study
