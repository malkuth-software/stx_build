#include "network.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace stx_boot {
namespace {
struct Visit {
    Unit node{};
    Index cursor{};
};

void offsets(std::vector<Index>& starts) {
    Index total=0U;
    for (Index& start : starts) {
        const Index count=start;
        start=total;
        total+=count;
    }
}

void adjacency(const Index count,const std::span<const Link> edges,
               std::vector<Index>& first,std::vector<Unit>& dest,const bool reverse) {
    first.assign(count+1U,0U);
    dest.resize(edges.size());
    for (const Link link : edges) {
        const Unit from=reverse?link.to:link.from;
        ++first[from.id];
    }
    offsets(first);
    std::vector<Index> write=first;
    for (const Link link : edges) {
        const Unit from=reverse?link.to:link.from;
        const Unit to=reverse?link.from:link.to;
        const Index slot=write[from.id]++;
        dest[slot]=to;
    }
}
} // namespace

void add(Cost& total,const Cost item,Index& flags) noexcept {
    constexpr Cost limit=std::numeric_limits<Cost>::max();
    if (limit-total<item) {
        total=limit;
        flags|=saturated;
    } else total+=item;
}

void inherit(Weight& parent,const Weight& child) noexcept {
    add(parent.work,child.work,parent.flags);
    parent.chain=std::max(parent.chain,child.chain);
    parent.depth=std::max(parent.depth,child.depth+1U);
    parent.flags|=child.flags;
}

Visits visits(const Cost frequency,const Cost entry) noexcept {
    if (!entry) return Visits{one_visit};
    const Cost whole=frequency/entry;
    if (whole>=visit_limit/one_visit) return Visits{visit_limit};
    // Both terms of the remainder lose the same low bits when the shift
    // would not fit. The fraction stays below one visit.
    Cost rest=frequency%entry;
    Cost base=entry;
    if (base>=visit_limit) {
        rest/=one_visit;
        base/=one_visit;
    }
    const Cost fraction=std::min(rest*one_visit/base,one_visit-1U);
    return Visits{whole*one_visit+fraction};
}

Cost scale(const Cost cost,const Visits visits) noexcept {
    constexpr Cost limit=std::numeric_limits<Cost>::max();
    const Cost high=cost/one_visit;
    const Cost low=cost%one_visit;
    const Cost small=low*visits.parts/one_visit;
    if (high && visits.parts>(limit-small)/high) return limit;
    return high*visits.parts+small;
}

void Network::build(const Index count,const std::span<const Link> edges) {
    if (count>vertex_limit || edges.size()>edge_limit) throw std::length_error("graph capacity");
    for (const Link link : edges) {
        if (link.from.id>=count || link.to.id>=count) throw std::invalid_argument("unbound endpoint");
    }
    summary_=Summary{};
    adjacency(count,edges,first_,next_,false);
    std::vector<Index> reverse{};
    std::vector<Unit> parents{};
    adjacency(count,edges,reverse,parents,true);
    std::vector<unsigned char> seen(count,0U);
    std::vector<Visit> stack{};
    std::vector<Unit> post{};
    stack.reserve(count);
    post.reserve(count);
    for (Index root=0;root<count;++root) {
        if (seen[root]) continue;
        seen[root]=1U;
        stack.push_back(Visit{Unit{root},first_[root]});
        while (!stack.empty()) {
            Visit& visit=stack.back();
            if (visit.cursor==first_[visit.node.id+1U]) {
                post.push_back(visit.node);
                stack.pop_back();
                continue;
            }
            const Unit child=next_[visit.cursor++];
            if (seen[child.id]) continue;
            seen[child.id]=1U;
            stack.push_back(Visit{child,first_[child.id]});
        }
    }
    component_.assign(count,absent);
    ordered_.clear();
    ordered_.reserve(count);
    group_.clear();
    group_.reserve(count+1U);
    for (Index k=count;k!=0U;--k) {
        const Unit root=post[k-1U];
        if (component_[root.id]!=absent) continue;
        const Index id=summary_.components++;
        const Index begin=static_cast<Index>(ordered_.size());
        group_.push_back(begin);
        component_[root.id]=id;
        ordered_.push_back(root);
        for (Index p=begin;p<ordered_.size();++p) {
            const Unit current=ordered_[p];
            for (Index i=reverse[current.id];i<reverse[current.id+1U];++i) {
                const Unit parent=parents[i];
                if (component_[parent.id]!=absent) continue;
                component_[parent.id]=id;
                ordered_.push_back(parent);
            }
        }
    }
    group_.push_back(count);
}

std::span<const Unit> Network::children(const Unit node) const & noexcept {
    const Index start=first_[node.id];
    return std::span<const Unit>(next_).subspan(start,first_[node.id+1U]-start);
}

std::span<const Unit> Network::members(const Index id) const & noexcept {
    const Index start=group_[id];
    return std::span<const Unit>(ordered_).subspan(start,group_[id+1U]-start);
}

Summary Network::propagate(const std::span<Weight> prices) {
    if (prices.size()!=ordered_.size()) throw std::invalid_argument("missing graph weights");
    Summary result{};
    result.components=summary_.components;
    // Every direct call occurrence is a separate term. A recursive or
    // looping component is represented once with an open repeat count.
    for (Index k=result.components;k!=0U;--k) {
        const Index id=k-1U;
        Weight sum{};
        Cost local=0U;
        bool cycle=false;
        for (const Unit node : members(id)) {
            const Weight& body=prices[node.id];
            add(sum.work,body.work,sum.flags);
            add(local,body.chain,sum.flags);
            sum.depth=std::max(sum.depth,body.depth);
            sum.flags|=body.flags;
            for (const Unit to : children(node)) {
                if (component(to)==id) {
                    cycle=true;
                    ++result.internal_edges;
                    continue;
                }
                inherit(sum,prices[to.id]);
                ++result.resolved;
            }
        }
        add(sum.chain,local,sum.flags);
        if (cycle) {
            sum.flags|=recursive;
            ++result.cycles;
        }
        result.depth=std::max(result.depth,sum.depth);
        for (const Unit node : members(id)) {
            sum.incoming=prices[node.id].incoming;
            prices[node.id]=sum;
            result.saturated_nodes+=static_cast<Index>((sum.flags&saturated)!=0U);
        }
    }
    // Call context flows back in the other direction. Saturation of a
    // work total cannot alter the topological traversal or truncate it.
    for (Index id=0;id<result.components;++id) {
        Index depth=0U;
        for (const Unit node : members(id)) depth=std::max(depth,prices[node.id].incoming);
        for (const Unit node : members(id)) {
            prices[node.id].incoming=depth;
            for (const Unit to : children(node)) {
                if (component(to)!=id)
                    prices[to.id].incoming=std::max(prices[to.id].incoming,depth+1U);
            }
        }
    }
    return result;
}
} // namespace stx_boot
