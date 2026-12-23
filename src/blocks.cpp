#include <stx_priroda/blocks.hpp>
#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace stx_priroda::stalls {
namespace {
constexpr Count none=std::numeric_limits<Count>::max();
constexpr Delay unreachable{unreached,unreached};

[[nodiscard]] Delay later(const Delay a,const Delay b) noexcept {
    const Delay result{std::max(a.minimum,b.minimum),std::max(a.padded,b.padded)};
    return result;
}

[[nodiscard]] Delay after(const Delay a,const Delay cost) noexcept {
    const Delay result{a.minimum+cost.minimum,a.padded+cost.padded};
    return result;
}

// A block's sites with their sources resolved to block positions or
// input numbers, so every sweep runs over the same short list.
struct Source { Count index{}; bool outside{}; };
struct Step {
    Count sources_end{};
    dispatch::Lane lane{};
    Delay cost{};
};

struct Machine {
    std::vector<Step> steps{};
    std::vector<Source> sources{};
    std::array<Delay,block_sites> launches{};
    Budget limits{};

    // One row of the summary. Row zero releases the first launch at zero.
    // Row k+1 releases input k at zero and nothing else, which makes every
    // date it cannot influence unreachable.
    void sweep(const Count row,Delay& last,Delay& finish) {
        constexpr Delay tick{1,1};
        Delay order=row?unreachable:Delay{};
        std::array<Count,block_sites> accesses{};
        Count memory=0U;
        Count heavy=none;
        Count cursor=0U;
        finish=unreachable;
        for (Count i=0U;i<steps.size();++i) {
            const Step& step=steps[i];
            Delay at=order;
            if (i>=limits.issue) at=later(at,after(launches[i-limits.issue],tick));
            if (step.lane==dispatch::Lane::memory) {
                if (memory>=limits.memory) at=later(at,after(launches[accesses[memory-limits.memory]],tick));
                accesses[memory]=i;
                ++memory;
            }
            if (step.lane==dispatch::Lane::product) {
                if (heavy!=none) at=later(at,after(launches[heavy],tick));
                heavy=i;
            }
            for (;cursor<step.sources_end;++cursor) {
                const Source& from=sources[cursor];
                if (from.outside) at=later(at,from.index+1U==row?Delay{}:unreachable);
                else at=later(at,after(launches[from.index],steps[from.index].cost));
            }
            launches[i]=at;
            order=at;
            finish=later(finish,after(at,step.cost));
        }
        last=order;
    }
};

// Sums with an unreachable term drift by at most the known work of one
// window and stay far below any real date.
[[nodiscard]] Delay settle(const Delay value) noexcept {
    const Delay result{value.minimum<0?unreached:value.minimum,value.padded<0?unreached:value.padded};
    return result;
}
} // namespace

Blocks Blocks::singles(const Window& window,const std::span<const Count> sequence) {
    Blocks result{};
    result.sequence_.assign(sequence.begin(),sequence.end());
    result.owner_.resize(window.size());
    result.blocks_.resize(window.size());
    for (Count k=0U;k<sequence.size();++k) {
        result.blocks_[k].sites=Range{k,k+1U};
        result.owner_[sequence[k]]=k;
    }
    result.summarize(window);
    return result;
}

Blocks Blocks::cut(const Window& window,const std::span<const Count> sequence,
                   const std::span<const Dates> launches,const Tick patience) {
    if (launches.size()!=sequence.size() || sequence.size()!=window.size())
        throw std::invalid_argument("block cut extent");
    Blocks result{};
    result.sequence_.assign(sequence.begin(),sequence.end());
    result.owner_.resize(window.size());
    result.divide(window,launches,patience);
    result.summarize(window);
    return result;
}

void Blocks::divide(const Window& window,const std::span<const Dates> launches,const Tick patience) {
    std::vector<Count> seen(window.values(),none);
    const Count n=window.size();
    // Every read in a topological sequence has an owner already. The
    // initial value names no block, so a broken sequence stays visible.
    std::fill(owner_.begin(),owner_.end(),none);
    Count first=0U;
    Count inputs=0U;
    for (Count k=0U;k<n;++k) {
        const Count site=sequence_[k];
        const Count block=static_cast<Count>(blocks_.size());
        Count fresh=0U;
        bool related=false;
        bool endless=false;
        for (const Read& read : window.reads(site)) {
            const bool inside=read.value<n && owner_[read.value]==block;
            related|=inside;
            endless|=inside && window.endless(read.value);
            fresh+=static_cast<Count>(!inside && seen[read.value]!=block);
        }
        bool end=false;
        if (k!=first) {
            const Dates& before=launches[k-1U];
            const Dates& now=launches[k];
            const Tick wait=std::max(now.minimum-before.minimum,now.padded-before.padded);
            end=!related || endless || (wait>1U && wait-1U>patience) ||
                k-first==block_sites || inputs+fresh>block_inputs;
        }
        if (end) {
            blocks_.push_back(Block{});
            blocks_.back().sites=Range{first,k};
            first=k;
            inputs=0U;
        }
        const Count current=static_cast<Count>(blocks_.size());
        for (const Read& read : window.reads(site)) {
            const bool inside=read.value<n && owner_[read.value]==current;
            if (inside || seen[read.value]==current) continue;
            seen[read.value]=current;
            ++inputs;
        }
        owner_[site]=current;
    }
    blocks_.push_back(Block{});
    blocks_.back().sites=Range{first,n};
}

void Blocks::summarize(const Window& window) {
    const Count n=window.size();
    Machine machine{};
    machine.limits=budget(window.architecture());
    services_.resize(n);
    std::vector<Count> port(window.values(),none);
    std::vector<Count> stamp(window.values(),none);
    std::vector<Count> uses(window.values(),0U);
    ports_.reserve(static_cast<std::size_t>(window.edges())+n);
    for (Count b=0U;b<blocks_.size();++b) {
        Block& block=blocks_[b];
        const Range span=block.sites;
        block.inputs.first=static_cast<Count>(ports_.size());
        block.effects.first=static_cast<Count>(effects_.size());
        machine.steps.clear();
        bool bounded=true;
        machine.sources.clear();
        std::int32_t integers=0;
        std::int32_t vectors=0;
        for (Count k=span.first;k<span.end;++k) {
            const Count site=sequence_[k];
            const dispatch::Service& service=window.service(site);
            for (const Read& read : window.reads(site)) {
                const Count v=read.value;
                const bool inside=v<n && owner_[v]==b;
                if (stamp[v]!=b) {
                    stamp[v]=b;
                    uses[v]=0U;
                    if (!inside) {
                        port[v]=static_cast<Count>(ports_.size())-block.inputs.first;
                        ports_.push_back(Read{v,false});
                    }
                }
                if (inside) machine.sources.push_back(Source{port[v],false});
                else {
                    ports_[block.inputs.first+port[v]].holds|=read.holds;
                    machine.sources.push_back(Source{port[v],true});
                }
                if (!read.holds) continue;
                ++uses[v];
                if (uses[v]!=window.holders(v) || window.kept(v)) continue;
                integers-=static_cast<std::int32_t>(window.bank(v)==Bank::integer);
                vectors-=static_cast<std::int32_t>(window.bank(v)==Bank::vector);
            }
            const bool lives=window.holders(site)!=0U || window.kept(site);
            integers+=static_cast<std::int32_t>(lives && window.bank(site)==Bank::integer);
            vectors+=static_cast<std::int32_t>(lives && window.bank(site)==Bank::vector);
            block.swell.integer=std::max(block.swell.integer,static_cast<Count>(std::max(integers,0)));
            block.swell.vector=std::max(block.swell.vector,static_cast<Count>(std::max(vectors,0)));
            // Within a block a site's port number is its own position.
            port[site]=k-span.first;
            stamp[site]=b;
            uses[site]=0U;
            bounded&=!window.endless(site);
            const std::int64_t quick=service.minimum;
            const Delay cost{quick,quick+service.padding};
            services_[site]=cost;
            machine.steps.push_back(Step{static_cast<Count>(machine.sources.size()),service.lane,cost});
            if (service.lane==dispatch::Lane::memory) effects_.push_back(site);
        }
        block.change=Change{integers,vectors};
        block.effects.end=static_cast<Count>(effects_.size());
        block.inputs.end=static_cast<Count>(ports_.size());
        block.outputs.first=block.inputs.end;
        for (Count k=span.first;k<span.end;++k) {
            const Count site=sequence_[k];
            bool leaves=window.kept(site);
            bool holds=leaves;
            for (const Reader& reader : window.readers(site)) {
                const bool outside=owner_[reader.site]!=b;
                leaves|=outside;
                holds|=outside && reader.holds;
            }
            if (leaves) ports_.push_back(Read{site,holds});
        }
        block.outputs.end=static_cast<Count>(ports_.size());
        Delay whole=services_[sequence_[span.first]];
        if (span.end-span.first>1U) {
            block.delays=delays_.size();
            const Count rows=1U+block.inputs.end-block.inputs.first;
            for (Count row=0U;row<rows;++row) {
                Delay final{};
                Delay complete{};
                machine.sweep(row,final,complete);
                delays_.push_back(settle(final));
                delays_.push_back(settle(complete));
                if (!row) whole=complete;
                for (Count o=block.outputs.first;o<block.outputs.end;++o) {
                    const Count at=port[ports_[o].value];
                    delays_.push_back(settle(after(machine.launches[at],machine.steps[at].cost)));
                }
            }
        }
        const Tick low=static_cast<Tick>(whole.minimum);
        const Tick high=static_cast<Tick>(whole.padded);
        block.time=bounded?Bound::within(low,high-low):Bound::at_least(low);
    }
}

std::span<const Read> Blocks::inputs(const Count block) const & noexcept {
    const Range range=blocks_[block].inputs;
    const std::span<const Read> all(ports_);
    return all.subspan(range.first,range.end-range.first);
}

std::span<const Read> Blocks::outputs(const Count block) const & noexcept {
    const Range range=blocks_[block].outputs;
    const std::span<const Read> all(ports_);
    return all.subspan(range.first,range.end-range.first);
}

std::span<const Count> Blocks::effects(const Count block) const & noexcept {
    const Range range=blocks_[block].effects;
    const std::span<const Count> all(effects_);
    return all.subspan(range.first,range.end-range.first);
}

Delay Blocks::delay(const Count block,const Count row,const Count column) const noexcept {
    const Block& here=blocks_[block];
    if (here.sites.end-here.sites.first==1U) {
        if (column==last) return Delay{};
        return services_[sequence_[here.sites.first]];
    }
    const std::size_t width=2U+here.outputs.end-here.outputs.first;
    return delays_[here.delays+row*width+column];
}
} // namespace stx_priroda::stalls