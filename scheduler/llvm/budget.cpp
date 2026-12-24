#include "budget.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace stx_budget {
namespace {
constexpr std::uint32_t source=0U;
constexpr std::uint32_t sink=1U;
// Points are bucketed in groups of this many for the repair's search of
// the places that cover a point.
constexpr std::uint32_t bucket_points=64U;

[[nodiscard]] Cost add_capped(const Cost a,const Cost b) noexcept {
    const Cost sum=a+b;
    return sum>infinite?infinite:sum;
}

// A definition the plan may leave out: of a recomputable value, read by
// nothing at that instruction.
[[nodiscard]] bool droppable_place(const Value& value,const Place& place) noexcept {
    return value.remat && place.def && !place.use && place.drop>0 && place.fixed_register!=1;
}

[[nodiscard]] std::uint32_t register_node(const std::uint32_t place) noexcept {
    return 2U+2U*place;
}

[[nodiscard]] std::uint32_t invalid_node(const std::uint32_t place) noexcept {
    return 3U+2U*place;
}

struct Arc {
    std::uint32_t to{};
    std::uint32_t reverse{};
    Cost capacity{};
};

struct Pending {
    std::uint32_t from{};
    std::uint32_t to{};
    Cost capacity{};
};

// A parent of a tree node: the arc that reaches it, or one of these.
constexpr std::uint32_t no_parent=0xffffffffU;
constexpr std::uint32_t terminal_parent=0xfffffffeU;
constexpr std::uint32_t orphan_parent=0xfffffffdU;

enum class Tree : std::uint8_t { free, source, sink };

[[nodiscard]] bool infinite_cost(const Cost c) noexcept {
    return c>=infinite || c<=-infinite;
}

// One value's graph for a minimum cut: label 1 (in a register, or memory
// invalid) is the sink's side. The source and sink edges of each node are
// held as one residual, terminal_: above zero, room from the source; below,
// room to the sink. Only the price edges from the source change between
// steps; a change of price moves terminal_ by the same amount, which keeps
// the flow found so far valid (Kohli and Torr). The flow is Boykov and
// Kolmogorov's: two search trees grown from the terminals, a path where
// they meet, and orphans adopted after each augmentation; the source's
// tree at the end is the source side of the least cut.
class Cut final {
public:
    void build(const Value& value);
    // True if any capacity changed, so that the cut must be found again.
    [[nodiscard]] bool price(const std::vector<Cost>& sums,const std::vector<Cost>& mu,const Value& value);
    // The same with each place's price given directly.
    [[nodiscard]] bool price_places(const std::vector<Cost>& wanted);
    void flow();
    [[nodiscard]] Cost energy() const noexcept { return infeasible_?infinite:energy_-credit_; }
    [[nodiscard]] bool feasible() const noexcept { return !infeasible_; }
    void labels(std::vector<std::uint8_t>& in_register,std::vector<std::uint8_t>& invalid);
    // The labels of the last cut found, for a later solve that finds the
    // capacities unchanged.
    void last(std::vector<std::uint8_t>& in_register,std::vector<std::uint8_t>& invalid) const {
        in_register=in_register_;
        invalid=invalid_;
    }
    // Whether the cut was built for a value of this shape.
    [[nodiscard]] bool fits(const Value& value) const;

private:
    void add(std::uint32_t from,std::uint32_t to,Cost capacity);
    void move_terminal(std::uint32_t node,Cost amount);
    [[nodiscard]] bool set_price(std::uint32_t e,Cost wanted);
    void start_trees();
    // Grows the trees until they meet; the arc from the source's tree to
    // the sink's, or no_parent.
    [[nodiscard]] std::uint32_t grow();
    void augment(std::uint32_t middle);
    void adopt();
    [[nodiscard]] bool rooted(std::uint32_t node,std::uint32_t& depth);
    void activate(std::uint32_t node);
    void measure();

    std::vector<Pending> pending_{};
    std::vector<std::uint32_t> first_{};
    std::vector<Arc> arcs_{};
    // The capacities as built, for the energy of a cut.
    std::vector<Cost> built_{};
    // Each node's source and sink capacities apart from the prices.
    std::vector<Cost> from_source_{};
    std::vector<Cost> to_sink_{};
    std::vector<Cost> terminal_{};
    // The price each place was last given.
    std::vector<Cost> given_{};
    std::vector<Tree> tree_{};
    std::vector<std::uint32_t> parent_{};
    std::vector<std::uint32_t> stamp_{};
    std::vector<std::uint32_t> depth_{};
    std::vector<std::uint8_t> active_{};
    std::vector<std::uint32_t> queue_{};
    std::size_t head_{};
    std::vector<std::uint32_t> orphans_{};
    std::uint32_t time_{};
    std::uint32_t nodes_{};
    Cost energy_{};
    // The definitions that may be dropped, at their visits: kept, they cost
    // that much, so the energy is counted from minus their sum.
    Cost credit_{};
    bool infeasible_{};
    bool fresh_{true};
    std::vector<std::uint8_t> in_register_{};
    std::vector<std::uint8_t> invalid_{};
    // The places and changes it was built from.
    std::vector<Place> places_{};
    std::vector<Change> changes_{};
    bool remat_{};
};

[[nodiscard]] bool same_place(const Place& a,const Place& b) noexcept {
    return a.first==b.first && a.count==b.count && a.grand_first==b.grand_first && a.grand_count==b.grand_count &&
           a.use==b.use && a.def==b.def && a.fixed_register==b.fixed_register && a.fixed_invalid==b.fixed_invalid &&
           a.lowered==b.lowered && a.drop==b.drop;
}

[[nodiscard]] bool same_change(const Change& a,const Change& b) noexcept {
    return a.from==b.from && a.to==b.to && a.raise==b.raise && a.store==b.store && a.frozen==b.frozen &&
           a.into_def==b.into_def;
}

bool Cut::fits(const Value& value) const {
    if (first_.empty()) return false;
    if (value.remat!=remat_ || value.places.size()!=places_.size() || value.changes.size()!=changes_.size()) return false;
    for (std::size_t e=0U;e<places_.size();++e) {
        if (!same_place(places_[e],value.places[e])) return false;
    }
    for (std::size_t c=0U;c<changes_.size();++c) {
        if (!same_change(changes_[c],value.changes[c])) return false;
    }
    return true;
}

void Cut::add(const std::uint32_t from,const std::uint32_t to,const Cost capacity) {
    const Cost held=capacity>infinite?infinite:capacity;
    if (from==source) {
        from_source_[to]=add_capped(from_source_[to],held);
        return;
    }
    if (to==sink) {
        to_sink_[from]=add_capped(to_sink_[from],held);
        return;
    }
    Pending edge{};
    edge.from=from;
    edge.to=to;
    edge.capacity=held;
    pending_.push_back(edge);
}

void Cut::build(const Value& value) {
    const std::uint32_t places=static_cast<std::uint32_t>(value.places.size());
    nodes_=2U+2U*places;
    ++work().cuts;
    work().nodes+=nodes_;
    work().biggest=std::max<std::uint64_t>(work().biggest,nodes_);
    pending_.clear();
    from_source_.assign(nodes_,0);
    to_sink_.assign(nodes_,0);
    credit_=0;
    for (std::uint32_t e=0U;e<places;++e) {
        const Place& place=value.places[e];
        const std::uint32_t reg=register_node(e);
        const std::uint32_t inv=invalid_node(e);
        const bool droppable=droppable_place(value,place);
        const bool must=place.use || (place.def && !droppable) || place.fixed_register==1;
        if (must) add(reg,sink,infinite);
        if (droppable) {
            add(source,reg,place.drop);
            credit_=add_capped(credit_,place.drop);
        }
        if (place.fixed_register==0 || place.lowered) add(source,reg,infinite);
        if (place.def || place.fixed_invalid==1) add(inv,sink,infinite);
        if (place.fixed_invalid==0) add(source,inv,infinite);
        // Out of a register, memory must hold the value, unless LLVM can
        // recompute it: forbid (not in a register, memory invalid).
        if (!value.remat) add(reg,inv,infinite);
    }
    for (const Change& change : value.changes) {
        const std::uint32_t ra=register_node(change.from);
        const std::uint32_t rb=register_node(change.to);
        const std::uint32_t na=invalid_node(change.from);
        const std::uint32_t nb=invalid_node(change.to);
        if (change.frozen) {
            add(ra,rb,infinite);
            add(rb,ra,infinite);
            add(na,nb,infinite);
            add(nb,na,infinite);
            continue;
        }
        // Raising: (out, in) costs raise.
        add(ra,rb,change.raise);
        // A store: (invalid, valid) costs store.
        add(nb,na,change.store);
        // Validity is never lost between definitions: forbid (valid, invalid).
        if (!change.into_def) add(na,nb,infinite);
    }
    // Compressed rows: arcs grouped by their tail.
    std::vector<std::uint32_t> count(nodes_+1U,0U);
    for (const Pending& edge : pending_) {
        ++count[edge.from+1U];
        ++count[edge.to+1U];
    }
    for (std::uint32_t v=0U;v<nodes_;++v) count[v+1U]+=count[v];
    first_=count;
    arcs_.assign(2U*pending_.size(),Arc{});
    built_.assign(2U*pending_.size(),0);
    std::vector<std::uint32_t> fill(count.begin(),count.end()-1);
    for (std::size_t k=0U;k<pending_.size();++k) {
        const Pending& edge=pending_[k];
        const std::uint32_t forward=fill[edge.from]++;
        const std::uint32_t backward=fill[edge.to]++;
        arcs_[forward].to=edge.to;
        arcs_[forward].reverse=backward;
        arcs_[forward].capacity=edge.capacity;
        arcs_[backward].to=edge.from;
        arcs_[backward].reverse=forward;
        arcs_[backward].capacity=0;
        built_[forward]=edge.capacity;
    }
    // Both terminal edges of a node carry their common part straight
    // through: only the difference stays.
    infeasible_=false;
    terminal_.assign(nodes_,0);
    for (std::uint32_t v=2U;v<nodes_;++v) {
        const bool from_infinite=from_source_[v]>=infinite;
        const bool to_infinite=to_sink_[v]>=infinite;
        if (from_infinite && to_infinite) infeasible_=true;
        if (from_infinite) terminal_[v]=infinite;
        else if (to_infinite) terminal_[v]=-infinite;
        else terminal_[v]=from_source_[v]-to_sink_[v];
    }
    given_.assign(places,0);
    tree_.assign(nodes_,Tree::free);
    parent_.assign(nodes_,no_parent);
    stamp_.assign(nodes_,0U);
    depth_.assign(nodes_,0U);
    active_.assign(nodes_,0U);
    queue_.clear();
    orphans_.clear();
    time_=0U;
    energy_=0;
    fresh_=true;
    pending_.clear();
    places_=value.places;
    changes_=value.changes;
    remat_=value.remat;
}

void Cut::move_terminal(const std::uint32_t node,const Cost amount) {
    Cost& held=terminal_[node];
    if (infinite_cost(held)) return;
    held+=amount;
    if (held>=infinite) held=infinite;
    if (held<=-infinite) held=-infinite;
}

bool Cut::set_price(const std::uint32_t e,const Cost wanted) {
    if (wanted==given_[e] && !fresh_) return false;
    // The residual from the source moves by the change of price; flow
    // already through the node stays (a fall below it becomes room to the
    // sink, the same cut plus a constant).
    const std::uint32_t reg=register_node(e);
    if (wanted>=infinite || given_[e]>=infinite) {
        // Prices stay below infinite (λ is capped, the improvement prices
        // finitely); kept for safety.
        terminal_[reg]=wanted>=infinite?infinite:terminal_[reg];
    } else {
        move_terminal(reg,wanted-given_[e]);
    }
    given_[e]=wanted;
    return true;
}

bool Cut::price(const std::vector<Cost>& sums,const std::vector<Cost>& mu,const Value& value) {
    bool changed=false;
    const std::uint32_t places=static_cast<std::uint32_t>(value.places.size());
    for (std::uint32_t e=0U;e<places;++e) {
        const Place& place=value.places[e];
        Cost wanted=0;
        if (place.count) wanted=sums[place.first+place.count]-sums[place.first];
        for (std::uint32_t k=place.grand_first;k<place.grand_first+place.grand_count;++k)
            wanted=add_capped(wanted,mu[value.grand[k]]);
        wanted=wanted>=infinite?infinite:wanted*static_cast<Cost>(value.width);
        if (wanted>infinite) wanted=infinite;
        if (set_price(e,wanted)) changed=true;
    }
    const bool first=fresh_;
    fresh_=false;
    return changed || first;
}

bool Cut::price_places(const std::vector<Cost>& wanted) {
    bool changed=false;
    for (std::uint32_t e=0U;e<wanted.size();++e) {
        if (set_price(e,wanted[e]>infinite?infinite:wanted[e])) changed=true;
    }
    const bool first=fresh_;
    fresh_=false;
    return changed || first;
}

void Cut::activate(const std::uint32_t node) {
    if (active_[node]) return;
    active_[node]=1U;
    queue_.push_back(node);
}

// Fresh trees on the residual graph kept from the last flow: the nodes
// with room from the source root the source's tree, those with room to the
// sink the sink's.
void Cut::start_trees() {
    queue_.clear();
    head_=0U;
    orphans_.clear();
    for (std::uint32_t v=2U;v<nodes_;++v) {
        active_[v]=0U;
        stamp_[v]=0U;
        depth_[v]=0U;
        if (terminal_[v]>0) {
            tree_[v]=Tree::source;
            parent_[v]=terminal_parent;
            activate(v);
        } else if (terminal_[v]<0) {
            tree_[v]=Tree::sink;
            parent_[v]=terminal_parent;
            activate(v);
        } else {
            tree_[v]=Tree::free;
            parent_[v]=no_parent;
        }
    }
    time_=1U;
}

std::uint32_t Cut::grow() {
    while (head_<queue_.size()) {
        const std::uint32_t v=queue_[head_];
        if (!active_[v] || tree_[v]==Tree::free) {
            active_[v]=0U;
            ++head_;
            continue;
        }
        for (std::uint32_t a=first_[v];a<first_[v+1U];++a) {
            const Arc& arc=arcs_[a];
            const std::uint32_t w=arc.to;
            if (tree_[v]==Tree::source) {
                if (arc.capacity<=0) continue;
                if (tree_[w]==Tree::free) {
                    tree_[w]=Tree::source;
                    parent_[w]=a;
                    stamp_[w]=stamp_[v];
                    depth_[w]=depth_[v]+1U;
                    activate(w);
                } else if (tree_[w]==Tree::sink) {
                    return a;
                }
            } else {
                if (arcs_[arc.reverse].capacity<=0) continue;
                if (tree_[w]==Tree::free) {
                    tree_[w]=Tree::sink;
                    parent_[w]=arc.reverse;
                    stamp_[w]=stamp_[v];
                    depth_[w]=depth_[v]+1U;
                    activate(w);
                } else if (tree_[w]==Tree::source) {
                    return arc.reverse;
                }
            }
        }
        // Every arc looked at: the node leaves the queue until it is
        // activated again.
        active_[v]=0U;
        ++head_;
    }
    return no_parent;
}

// Pushes the bottleneck along source root ... u -> w ... sink root, where
// middle is the arc u -> w; saturated tree arcs leave orphans.
void Cut::augment(const std::uint32_t middle) {
    const std::uint32_t u=arcs_[arcs_[middle].reverse].to;
    const std::uint32_t w=arcs_[middle].to;
    Cost least=arcs_[middle].capacity;
    // Up the source's tree: parent arcs point from parent to child.
    std::uint32_t at=u;
    while (parent_[at]!=terminal_parent) {
        const std::uint32_t a=parent_[at];
        least=std::min(least,arcs_[a].capacity);
        at=arcs_[arcs_[a].reverse].to;
    }
    least=std::min(least,terminal_[at]);
    // Down the sink's tree: parent arcs point from child to parent.
    at=w;
    while (parent_[at]!=terminal_parent) {
        const std::uint32_t a=parent_[at];
        least=std::min(least,arcs_[a].capacity);
        at=arcs_[a].to;
    }
    least=std::min(least,-terminal_[at]);
    if (least>=infinite) {
        infeasible_=true;
        return;
    }
    Arc& crossing=arcs_[middle];
    if (crossing.capacity<infinite) crossing.capacity-=least;
    Arc& crossing_back=arcs_[crossing.reverse];
    crossing_back.capacity=add_capped(crossing_back.capacity,least);
    at=u;
    while (parent_[at]!=terminal_parent) {
        const std::uint32_t a=parent_[at];
        Arc& arc=arcs_[a];
        if (arc.capacity<infinite) arc.capacity-=least;
        Arc& back=arcs_[arc.reverse];
        back.capacity=add_capped(back.capacity,least);
        const std::uint32_t up=back.to;
        if (arc.capacity==0) {
            parent_[at]=orphan_parent;
            orphans_.push_back(at);
        }
        at=up;
    }
    move_terminal(at,-least);
    if (terminal_[at]==0) {
        parent_[at]=orphan_parent;
        orphans_.push_back(at);
    }
    at=w;
    while (parent_[at]!=terminal_parent) {
        const std::uint32_t a=parent_[at];
        Arc& arc=arcs_[a];
        if (arc.capacity<infinite) arc.capacity-=least;
        Arc& back=arcs_[arc.reverse];
        back.capacity=add_capped(back.capacity,least);
        const std::uint32_t down=arc.to;
        if (arc.capacity==0) {
            parent_[at]=orphan_parent;
            orphans_.push_back(at);
        }
        at=down;
    }
    move_terminal(at,least);
    if (terminal_[at]==0) {
        parent_[at]=orphan_parent;
        orphans_.push_back(at);
    }
}

// Whether a node's path of parents reaches its terminal, and its depth;
// stamps the path walked with the current time (Kolmogorov's heuristic).
bool Cut::rooted(const std::uint32_t node,std::uint32_t& depth) {
    std::uint32_t steps=0U;
    std::uint32_t at=node;
    bool reached=false;
    for (;;) {
        if (stamp_[at]==time_) {
            steps+=depth_[at];
            reached=true;
            break;
        }
        const std::uint32_t a=parent_[at];
        if (a==terminal_parent) {
            stamp_[at]=time_;
            depth_[at]=1U;
            steps+=1U;
            reached=true;
            break;
        }
        if (a==orphan_parent || a==no_parent) break;
        ++steps;
        at=tree_[at]==Tree::source?arcs_[arcs_[a].reverse].to:arcs_[a].to;
    }
    if (!reached) return false;
    depth=steps;
    // Stamp the path walked, with each node's depth.
    at=node;
    std::uint32_t d=steps;
    while (stamp_[at]!=time_) {
        stamp_[at]=time_;
        depth_[at]=d;
        --d;
        const std::uint32_t a=parent_[at];
        at=tree_[at]==Tree::source?arcs_[arcs_[a].reverse].to:arcs_[a].to;
    }
    return true;
}

void Cut::adopt() {
    while (!orphans_.empty()) {
        const std::uint32_t o=orphans_.back();
        orphans_.pop_back();
        const Tree side=tree_[o];
        // A node with room to its own terminal roots itself again.
        if ((side==Tree::source && terminal_[o]>0) || (side==Tree::sink && terminal_[o]<0)) {
            parent_[o]=terminal_parent;
            stamp_[o]=time_;
            depth_[o]=1U;
            continue;
        }
        std::uint32_t best_arc=no_parent;
        std::uint32_t best_depth=0xffffffffU;
        for (std::uint32_t a=first_[o];a<first_[o+1U];++a) {
            const Arc& arc=arcs_[a];
            const std::uint32_t w=arc.to;
            if (tree_[w]!=side) continue;
            // The arc from w to o (source's tree) or from o to w (sink's)
            // must have room.
            const Cost room=side==Tree::source?arcs_[arc.reverse].capacity:arc.capacity;
            if (room<=0) continue;
            std::uint32_t d=0U;
            if (!rooted(w,d)) continue;
            if (d<best_depth) {
                best_depth=d;
                best_arc=side==Tree::source?arc.reverse:a;
            }
        }
        if (best_arc!=no_parent) {
            parent_[o]=best_arc;
            stamp_[o]=time_;
            depth_[o]=best_depth+1U;
            continue;
        }
        // No parent: o leaves its tree; neighbours that could reach it
        // become active, and its children orphans.
        for (std::uint32_t a=first_[o];a<first_[o+1U];++a) {
            const Arc& arc=arcs_[a];
            const std::uint32_t w=arc.to;
            if (tree_[w]!=side) continue;
            const Cost room=side==Tree::source?arcs_[arc.reverse].capacity:arc.capacity;
            if (room>0) activate(w);
            const std::uint32_t p=parent_[w];
            if (p==terminal_parent || p==orphan_parent || p==no_parent) continue;
            const std::uint32_t up=side==Tree::source?arcs_[arcs_[p].reverse].to:arcs_[p].to;
            if (up==o) {
                parent_[w]=orphan_parent;
                orphans_.push_back(w);
            }
        }
        tree_[o]=Tree::free;
        parent_[o]=no_parent;
        active_[o]=0U;
    }
    ++time_;
}

void Cut::flow() {
    ++work().flows;
    if (infeasible_) return;
    start_trees();
    for (;;) {
        const std::uint32_t middle=grow();
        if (middle==no_parent) break;
        ++work().phases;
        augment(middle);
        if (infeasible_) return;
        adopt();
    }
    measure();
}

// The cut's cost under the prices: source edges into the sink's side, sink
// edges out of the source's side, and arcs between, as built.
void Cut::measure() {
    Cost total=0;
    const std::uint32_t places=(nodes_-2U)/2U;
    for (std::uint32_t v=2U;v<nodes_;++v) {
        const bool on_source=tree_[v]==Tree::source;
        Cost from=from_source_[v];
        if (v>=2U && ((v-2U)&1U)==0U && (v-2U)/2U<places) from=add_capped(from,given_[(v-2U)/2U]);
        if (!on_source) total=add_capped(total,from);
        else total=add_capped(total,to_sink_[v]);
        if (!on_source) continue;
        for (std::uint32_t a=first_[v];a<first_[v+1U];++a) {
            if (tree_[arcs_[a].to]==Tree::source) continue;
            total=add_capped(total,built_[a]);
        }
    }
    work().scanned+=arcs_.size();
    if (total>=infinite) infeasible_=true;
    energy_=total;
}

void Cut::labels(std::vector<std::uint8_t>& in_register,std::vector<std::uint8_t>& invalid) {
    const std::uint32_t places=(nodes_-2U)/2U;
    in_register.assign(places,0U);
    invalid.assign(places,0U);
    for (std::uint32_t e=0U;e<places;++e) {
        in_register[e]=tree_[register_node(e)]==Tree::source?0U:1U;
        invalid[e]=tree_[invalid_node(e)]==Tree::source?0U:1U;
    }
    in_register_=in_register;
    invalid_=invalid;
}

void prefix(const std::vector<Cost>& lambda,std::vector<Cost>& sums) {
    sums.assign(lambda.size()+1U,0);
    for (std::size_t p=0U;p<lambda.size();++p) sums[p+1U]=add_capped(sums[p],lambda[p]);
}

void add_load(const Value& value,const std::vector<std::uint8_t>& in_register,std::vector<Cost>& load,
              std::vector<std::uint32_t>& through,const Cost sign) {
    for (std::size_t e=0U;e<value.places.size();++e) {
        if (!in_register[e]) continue;
        const Place& place=value.places[e];
        for (std::uint32_t k=place.grand_first;k<place.grand_first+place.grand_count;++k) {
            if (sign>0) through[value.grand[k]]+=value.width;
            else through[value.grand[k]]-=value.width;
        }
        for (std::uint32_t p=place.first;p<place.first+place.count;++p) load[p]+=sign*static_cast<Cost>(value.width);
    }
}

// The least of curve(h + shift) - mu*h over the curve's finite entries, and
// the h that takes it.
[[nodiscard]] Cost grandchild_term(const Grandchild& child,const Cost mu,std::uint32_t& best_h) {
    Cost best=infinite;
    best_h=0U;
    for (std::size_t k=child.shift;k<child.curve.size();++k) {
        if (child.curve[k]>=infinite) continue;
        const std::uint32_t h=static_cast<std::uint32_t>(k-child.shift);
        const Cost term=child.curve[k]-mu*static_cast<Cost>(h);
        if (term<best) {
            best=term;
            best_h=h;
        }
    }
    return best;
}

[[nodiscard]] Cost curve_at(const Grandchild& child,const std::uint32_t units) {
    const std::size_t k=static_cast<std::size_t>(child.shift)+units;
    if (k>=child.curve.size()) return infinite;
    return child.curve[k];
}

// The repaired cost at h units, for decisions; the lower curve if absent.
[[nodiscard]] Cost upper_at(const Grandchild& child,const std::uint32_t units) {
    const std::size_t k=static_cast<std::size_t>(child.shift)+units;
    if (k>=child.upper.size()) return curve_at(child,units);
    return std::max(child.upper[k],curve_at(child,units));
}

// Places that cover each bucket of points, for the repair.
struct Coverage {
    std::vector<std::uint32_t> first{};
    std::vector<std::uint32_t> value{};
    std::vector<std::uint32_t> place{};
};

void cover(const Problem& problem,Coverage& coverage) {
    const std::uint32_t buckets=problem.points/bucket_points+1U;
    std::vector<std::uint32_t> count(buckets+1U,0U);
    for (const Value& value : problem.values) {
        for (const Place& place : value.places) {
            if (!place.count) continue;
            const std::uint32_t a=place.first/bucket_points;
            const std::uint32_t b=(place.first+place.count-1U)/bucket_points;
            for (std::uint32_t k=a;k<=b;++k) ++count[k+1U];
        }
    }
    for (std::uint32_t k=0U;k<buckets;++k) count[k+1U]+=count[k];
    coverage.first=count;
    coverage.value.assign(count[buckets],0U);
    coverage.place.assign(count[buckets],0U);
    std::vector<std::uint32_t> fill(count.begin(),count.end()-1);
    for (std::uint32_t v=0U;v<problem.values.size();++v) {
        const Value& value=problem.values[v];
        for (std::uint32_t e=0U;e<value.places.size();++e) {
            const Place& place=value.places[e];
            if (!place.count) continue;
            const std::uint32_t a=place.first/bucket_points;
            const std::uint32_t b=(place.first+place.count-1U)/bucket_points;
            for (std::uint32_t k=a;k<=b;++k) {
                coverage.value[fill[k]]=v;
                coverage.place[fill[k]]=e;
                ++fill[k];
            }
        }
    }
}

struct Labels {
    std::vector<std::vector<std::uint8_t>> in_register{};
    std::vector<std::vector<std::uint8_t>> invalid{};
};


// The least real cost of lowering one of the candidates; their indexes into
// the coverage, with the chosen value's new labels.
struct Lowering {
    bool found{};
    std::uint32_t value{};
    std::uint32_t place{};
    Cost delta{};
    std::vector<std::uint8_t> in_register{};
    std::vector<std::uint8_t> invalid{};
};

// What lowering a place costs, from its neighbours alone: a raising back
// on each change out of it into a register, and a store on the cheapest
// change into it if memory is not yet valid there. Candidates are ranked by
// this; only the one chosen is cut exactly.
[[nodiscard]] Cost estimate(const Value& value,const Labels& labels,const std::uint32_t v,const std::uint32_t e) {
    Cost raise=0;
    Cost store=infinite;
    bool entered=false;
    for (const Change& change : value.changes) {
        if (change.from==e && labels.in_register[v][change.to]) raise=add_capped(raise,change.frozen?infinite:change.raise);
        if (change.to==e) {
            entered=true;
            store=std::min(store,change.frozen?infinite:change.store);
        }
    }
    if (value.remat || !labels.invalid[v][e]) return raise;
    return add_capped(raise,entered?store:0);
}

void consider(std::vector<Value>& values,const Labels& labels,const std::vector<std::vector<std::uint8_t>>& refused,
              const std::uint32_t v,const std::uint32_t e,Lowering& best) {
    const Value& value=values[v];
    const Place& place=value.places[e];
    if (!labels.in_register[v][e] || place.use || place.fixed_register==1 || place.lowered) return;
    if (place.def && !droppable_place(value,place)) return;
    // A place whose lowering left its value no cut (joined to a use by a
    // frozen edge, say) is not tried again in this repair.
    if (!refused[v].empty() && refused[v][e]) return;
    const Cost delta=estimate(value,labels,v,e);
    if (best.found && (delta>best.delta || (delta==best.delta && (v>best.value || (v==best.value && e>=best.place))))) return;
    best.found=true;
    best.value=v;
    best.place=e;
    best.delta=delta;
}

// The chosen lowering, cut exactly; false if the value cannot take it.
// Each value's cut through one solve's repairs: built once, with no place
// lowered; a lowered place is priced above all the value can cost, so the
// graph keeps its shape and the last flow stays.
struct Repairs {
    std::vector<Cut> cuts{};
    std::vector<std::uint8_t> built{};
};

[[nodiscard]] bool apply(std::vector<Value>& values,Labels& labels,const std::vector<Cost>& sums,const std::vector<Cost>& mu,
                         Lowering& best,Repairs& repairs) {
    Value& value=values[best.value];
    value.places[best.place].lowered=true;
    if (repairs.cuts.size()!=values.size()) {
        repairs.cuts.assign(values.size(),Cut{});
        repairs.built.assign(values.size(),0U);
    }
    Cut& cut=repairs.cuts[best.value];
    if (!repairs.built[best.value]) {
        Value plain=value;
        for (Place& place : plain.places) place.lowered=false;
        cut.build(plain);
        repairs.built[best.value]=1U;
    }
    Cost dearest=1;
    for (const Change& change : value.changes) dearest=add_capped(dearest,add_capped(change.raise,change.store));
    for (const Place& place : value.places) {
        if (droppable_place(value,place)) dearest=add_capped(dearest,place.drop);
    }
    std::vector<Cost> wanted(value.places.size(),0);
    for (std::size_t e=0U;e<value.places.size();++e) {
        const Place& place=value.places[e];
        Cost price=0;
        if (place.count) price=sums[place.first+place.count]-sums[place.first];
        for (std::uint32_t k=place.grand_first;k<place.grand_first+place.grand_count;++k) price=add_capped(price,mu[value.grand[k]]);
        price=price>=infinite?infinite:price*static_cast<Cost>(value.width);
        if (place.lowered) price=add_capped(price,dearest);
        wanted[e]=price>infinite?infinite:price;
    }
    if (cut.price_places(wanted)) cut.flow();
    bool taken=cut.feasible();
    if (taken) cut.labels(best.in_register,best.invalid);
    // A lowered place the cut still holds in a register (joined to a use)
    // is refused, as an infeasible cut was.
    for (std::size_t e=0U;taken && e<value.places.size();++e) {
        if (value.places[e].lowered && best.in_register[e]) taken=false;
    }
    if (!taken) {
        value.places[best.place].lowered=false;
        return false;
    }
    labels.in_register[best.value]=best.in_register;
    labels.invalid[best.value]=best.invalid;
    return true;
}

// The repair: at each point still over its budget, in line order, the value
// whose lowering costs least is lowered there; then each grandchild whose
// curve has no finite cost for the units kept through it loses one.
[[nodiscard]] bool repair(const Problem& problem,std::vector<Value>& values,Labels& labels,
                          const std::vector<Cost>& sums,const std::vector<Cost>& mu,const Coverage& coverage,
                          std::vector<std::uint32_t>& through,Repairs& repairs) {
    std::vector<Cost> load(problem.points,0);
    through.assign(problem.grandchildren.size(),0U);
    for (std::size_t v=0U;v<values.size();++v) add_load(values[v],labels.in_register[v],load,through,1);
    std::size_t rounds=0U;
    std::size_t limit=0U;
    for (const Value& value : values) limit+=value.places.size();
    limit=2U*limit+16U;
    std::vector<std::vector<std::uint8_t>> refused(values.size());
    for (;;) {
        bool changed=false;
        for (std::uint32_t p=0U;p<problem.points;++p) {
            while (load[p]>problem.budget[p]) {
                if (++rounds>limit) {
                    ++work().failed_rounds;
                    return false;
                }
                Lowering best{};
                const std::uint32_t k=p/bucket_points;
                for (std::uint32_t at=coverage.first[k];at<coverage.first[k+1U];++at) {
                    const std::uint32_t v=coverage.value[at];
                    const std::uint32_t e=coverage.place[at];
                    const Place& place=values[v].places[e];
                    if (p<place.first || p>=place.first+place.count) continue;
                    consider(values,labels,refused,v,e,best);
                }
                if (!best.found) {
                    ++work().failed_none;
                    return false;
                }
                add_load(values[best.value],labels.in_register[best.value],load,through,-1);
                const bool taken=apply(values,labels,sums,mu,best,repairs);
                add_load(values[best.value],labels.in_register[best.value],load,through,1);
                if (!taken) {
                    ++work().failed_taken;
                    if (refused[best.value].empty()) refused[best.value].assign(values[best.value].places.size(),0U);
                    refused[best.value][best.place]=1U;
                    continue;
                }
                changed=true;
            }
        }
        for (std::uint32_t g=0U;g<problem.grandchildren.size();++g) {
            while (curve_at(problem.grandchildren[g],through[g])>=infinite) {
                if (++rounds>limit) return false;
                Lowering best{};
                for (std::uint32_t v=0U;v<values.size();++v) {
                    for (std::uint32_t e=0U;e<values[v].places.size();++e) {
                        const Place& place=values[v].places[e];
                        bool passes=false;
                        for (std::uint32_t k=place.grand_first;k<place.grand_first+place.grand_count;++k)
                            passes=passes || values[v].grand[k]==g;
                        if (passes) consider(values,labels,refused,v,e,best);
                    }
                }
                if (!best.found) return false;
                add_load(values[best.value],labels.in_register[best.value],load,through,-1);
                const bool taken=apply(values,labels,sums,mu,best,repairs);
                add_load(values[best.value],labels.in_register[best.value],load,through,1);
                if (!taken) {
                    ++work().failed_taken;
                    if (refused[best.value].empty()) refused[best.value].assign(values[best.value].places.size(),0U);
                    refused[best.value][best.place]=1U;
                    continue;
                }
                changed=true;
            }
        }
        if (!changed) return true;
    }
}

[[nodiscard]] Cost least_change(const Problem& problem) {
    Cost least=infinite;
    for (const Value& value : problem.values) {
        for (const Change& change : value.changes) {
            if (change.frozen) continue;
            if (change.raise>0) least=std::min(least,change.raise);
            if (change.store>0) least=std::min(least,change.store);
        }
    }
    return least>=infinite?1:least;
}
} // namespace

Cost real_cost(const Value& value,const std::vector<std::uint8_t>& in_register,const std::vector<std::uint8_t>& invalid) {
    Cost total=0;
    for (std::size_t e=0U;e<value.places.size();++e) {
        if (droppable_place(value,value.places[e]) && !in_register[e]) total-=value.places[e].drop;
    }
    for (const Change& change : value.changes) {
        if (!in_register[change.from] && in_register[change.to]) total=add_capped(total,change.raise);
        if (invalid[change.from] && !invalid[change.to]) total=add_capped(total,change.store);
    }
    return total;
}

void forced_load(const Problem& problem,std::vector<Cost>& load) {
    load.assign(problem.points,0);
    for (const Value& value : problem.values) {
        for (const Place& place : value.places) {
            if (!place.count) continue;
            if (!place.use && !place.def && place.fixed_register!=1) continue;
            if (droppable_place(value,place)) continue;
            for (std::uint32_t p=place.first;p<place.first+place.count;++p) load[p]+=static_cast<Cost>(value.width);
        }
    }
}

std::vector<Cost> least_cuts(const Value& value,const std::vector<std::vector<Cost>>& prices) {
    std::vector<Cost> energies{};
    Cut cut{};
    cut.build(value);
    // Each price vector is per place; as sums over one point per place.
    std::vector<Cost> mu{};
    Value priced=value;
    for (std::uint32_t e=0U;e<priced.places.size();++e) {
        priced.places[e].first=e;
        priced.places[e].count=1U;
        priced.places[e].grand_count=0U;
    }
    priced.width=1U;
    for (const std::vector<Cost>& step : prices) {
        std::vector<Cost> sums(step.size()+1U,0);
        for (std::size_t e=0U;e<step.size();++e) sums[e+1U]=add_capped(sums[e],step[e]);
        if (cut.price(sums,mu,priced)) cut.flow();
        energies.push_back(cut.feasible()?cut.energy():infinite);
    }
    return energies;
}

Work& work() {
    thread_local Work counted{};
    return counted;
}

namespace {
// Each value in turn, the others held: its least real cost where a
// register is free (the budget not met by the others) and none where it is
// not, places through grandchildren kept as they are. A step is taken only
// if it costs less, so the plan stays within the budget and its cost only
// falls; the passes end when none does. The relaxed labels can leave a
// value in memory where the budget had room: the repair only lowers, and
// this raises it back.
[[nodiscard]] Cost improve(const Problem& problem,Labels& labels,std::vector<std::uint32_t>& through) {
    const std::uint32_t points=problem.points;
    const std::size_t count=problem.values.size();
    std::vector<Cost> load(points,0);
    through.assign(problem.grandchildren.size(),0U);
    for (std::size_t v=0U;v<count;++v) add_load(problem.values[v],labels.in_register[v],load,through,1);
    std::vector<Cost> cost(count,0);
    for (std::size_t v=0U;v<count;++v) cost[v]=real_cost(problem.values[v],labels.in_register[v],labels.invalid[v]);
    // A value's best answer depends only on the others' load at its points:
    // it is solved again only once some other value changed one of them.
    std::vector<std::uint64_t> touched(points,1U);
    std::vector<std::uint64_t> solved(count,0U);
    std::uint64_t clock=1U;
    // Each value keeps one cut, its places through grandchildren held as
    // they are (the improvement does not move those).
    std::vector<Cut> cuts(count);
    std::vector<Value> held(count);
    std::vector<std::uint8_t> built(count,0U);
    std::vector<Cost> wanted{};
    std::vector<std::uint8_t> in_register{};
    std::vector<std::uint8_t> invalid{};
    bool changed=true;
    while (changed) {
        changed=false;
        for (std::size_t v=0U;v<count;++v) {
            const Value& value=problem.values[v];
            // Nothing to gain below the value's least: every definition it may
            // drop dropped, and nothing raised.
            Cost least=0;
            Cost dearest=1;
            for (const Place& place : value.places) {
                if (droppable_place(value,place)) {
                    least-=place.drop;
                    dearest=add_capped(dearest,place.drop);
                }
            }
            if (cost[v]<=least) continue;
            bool stale=false;
            for (const Place& place : value.places) {
                for (std::uint32_t p=place.first;p<place.first+place.count && !stale;++p) stale=touched[p]>solved[v];
                if (stale) break;
            }
            if (!stale) continue;
            for (const Change& change : value.changes) dearest=add_capped(dearest,add_capped(change.raise,change.store));
            add_load(value,labels.in_register[v],load,through,-1);
            if (!built[v]) {
                held[v]=value;
                for (std::size_t e=0U;e<held[v].places.size();++e) {
                    if (held[v].places[e].grand_count) held[v].places[e].fixed_register=labels.in_register[v][e]?1:0;
                }
                cuts[v].build(held[v]);
                built[v]=1U;
            }
            // Free where the others leave a unit, forbidden where they do not:
            // a price above all this value can cost.
            wanted.assign(value.places.size(),0);
            for (std::size_t e=0U;e<value.places.size();++e) {
                const Place& place=value.places[e];
                for (std::uint32_t p=place.first;p<place.first+place.count;++p) {
                    if (load[p]+static_cast<Cost>(value.width)>problem.budget[p]) wanted[e]=dearest;
                }
            }
            if (cuts[v].price_places(wanted)) cuts[v].flow();
            // A place joined to a use can be priced out and still be in a
            // register: such a labelling is not taken.
            bool fits=cuts[v].feasible();
            if (fits) cuts[v].labels(in_register,invalid);
            for (std::size_t e=0U;fits && e<value.places.size();++e) {
                if (in_register[e] && wanted[e]!=0) fits=false;
            }
            solved[v]=clock;
            if (fits) {
                const Cost next=real_cost(value,in_register,invalid);
                if (next<cost[v]) {
                    labels.in_register[v]=in_register;
                    labels.invalid[v]=invalid;
                    cost[v]=next;
                    changed=true;
                    ++work().improved;
                    // The points whose load this changes.
                    ++clock;
                    for (const Place& place : value.places) {
                        for (std::uint32_t p=place.first;p<place.first+place.count;++p) touched[p]=clock;
                    }
                    solved[v]=clock;
                }
            }
            add_load(value,labels.in_register[v],load,through,1);
        }
    }
    Cost upper=0;
    for (std::size_t v=0U;v<count;++v) upper=add_capped(upper,cost[v]);
    for (std::size_t g=0U;g<problem.grandchildren.size();++g)
        upper=add_capped(upper,upper_at(problem.grandchildren[g],through[g]));
    return upper;
}
} // namespace

struct Warm::State {
    std::vector<Cut> cuts{};
};

Warm::Warm() : state_(std::make_unique<State>()) {}
Warm::~Warm()=default;
Warm::Warm(Warm&&) noexcept=default;
Warm& Warm::operator=(Warm&&) noexcept=default;

void Warm::clear() {
    (*state_).cuts.clear();
}

Plan solve(const Problem& problem,const Settings& settings,std::vector<Cost>& lambda,std::vector<Cost>& mu) {
    Warm none{};
    return solve(problem,settings,lambda,mu,none);
}

Plan solve(const Problem& problem,const Settings& settings,std::vector<Cost>& lambda,std::vector<Cost>& mu,Warm& warm) {
    Plan plan{};
    const std::uint32_t points=problem.points;
    lambda.resize(points,0);
    mu.resize(problem.grandchildren.size(),0);
    std::vector<Cost> must{};
    forced_load(problem,must);
    for (std::uint32_t p=0U;p<points;++p) {
        if (must[p]>problem.budget[p]) {
            plan.feasible=false;
            plan.lower=infinite;
            return plan;
        }
    }
    // Points where every value that could hold a register fits are not
    // contested: their price stays zero.
    std::vector<Cost> most(points,0);
    for (const Value& value : problem.values) {
        for (const Place& place : value.places) {
            for (std::uint32_t p=place.first;p<place.first+place.count;++p) most[p]+=static_cast<Cost>(value.width);
        }
    }
    std::vector<std::uint8_t> contested(points,0U);
    for (std::uint32_t p=0U;p<points;++p) {
        contested[p]=most[p]>problem.budget[p]?1U:0U;
        if (!contested[p]) lambda[p]=0;
    }
    // Cuts of values shaped as in the last solve given the same warm state
    // keep their flow and labels: only prices differ between such solves.
    std::vector<Cut>& cuts=(*warm.state_).cuts;
    if (cuts.size()!=problem.values.size()) cuts.assign(problem.values.size(),Cut{});
    std::vector<std::uint8_t> kept(problem.values.size(),0U);
    for (std::size_t v=0U;v<problem.values.size();++v) {
        if (cuts[v].fits(problem.values[v])) {
            kept[v]=1U;
            ++work().kept;
            continue;
        }
        cuts[v].build(problem.values[v]);
    }
    std::vector<Value> working=problem.values;
    Repairs repairs{};
    Coverage coverage{};
    cover(problem,coverage);
    const Cost gap=least_change(problem);
    Labels labels{};
    labels.in_register.resize(problem.values.size());
    labels.invalid.resize(problem.values.size());
    for (std::size_t v=0U;v<problem.values.size();++v) {
        if (kept[v]) cuts[v].last(labels.in_register[v],labels.invalid[v]);
    }
    std::vector<Cost> sums{};
    std::vector<Cost> load(points,0);
    std::vector<std::uint32_t> through(problem.grandchildren.size(),0U);
    std::vector<std::uint32_t> chosen(problem.grandchildren.size(),0U);
    Cost best_lower=-infinite;
    Cost best_upper=infinite;
    Cost best_seen=-infinite;
    unsigned stale=0U;
    unsigned halvings=0U;
    Labels best_labels{};
    std::vector<std::uint32_t> best_through{};
    const unsigned steps=std::max(1U,settings.steps);
    for (unsigned k=0U;k<steps;++k) {
        prefix(lambda,sums);
        Cost total=0;
        bool solvable=true;
        for (std::size_t v=0U;v<problem.values.size();++v) {
            // A cut whose capacities did not change keeps its flow and its
            // labels.
            if (cuts[v].price(sums,mu,problem.values[v])) {
                cuts[v].flow();
                if (!cuts[v].feasible()) {
                    solvable=false;
                    break;
                }
                cuts[v].labels(labels.in_register[v],labels.invalid[v]);
            }
            total=add_capped(total,cuts[v].energy());
        }
        if (!solvable) {
            plan.feasible=false;
            plan.lower=infinite;
            return plan;
        }
        std::fill(load.begin(),load.end(),0);
        std::fill(through.begin(),through.end(),0U);
        for (std::size_t v=0U;v<problem.values.size();++v) add_load(problem.values[v],labels.in_register[v],load,through,1);
        Cost lower=total;
        bool unbounded=false;
        for (std::size_t g=0U;g<problem.grandchildren.size();++g) {
            const Cost term=grandchild_term(problem.grandchildren[g],mu[g],chosen[g]);
            if (term>=infinite) unbounded=true;
            lower=add_capped(lower,term);
        }
        for (std::uint32_t p=0U;p<points;++p) {
            if (contested[p]) lower-=lambda[p]*problem.budget[p];
        }
        if (unbounded) lower=infinite;
        best_lower=std::max(best_lower,lower);
        plan.steps=k+1U;
        const bool last=k+1U==steps;
        if ((k+1U)%std::max(1U,settings.repair_every)==0U || last || k==0U) {
            Labels trial=labels;
            for (Value& value : working) {
                for (Place& place : value.places) place.lowered=false;
            }
            std::vector<std::uint32_t> units{};
            if (repair(problem,working,trial,sums,mu,coverage,units,repairs)) {
                Cost upper=0;
                for (std::size_t v=0U;v<working.size();++v)
                    upper=add_capped(upper,real_cost(working[v],trial.in_register[v],trial.invalid[v]));
                for (std::size_t g=0U;g<problem.grandchildren.size();++g)
                    upper=add_capped(upper,upper_at(problem.grandchildren[g],units[g]));
                if (upper<best_upper) {
                    best_upper=upper;
                    best_labels=trial;
                    best_through=units;
                }
            }
            if (best_upper<infinite && best_upper-best_lower<gap) break;
        }
        if (last) break;
        // Polyak's step towards the best plan found, in integer arithmetic:
        // each price moves by its excess times (target - lower) over the
        // squared length of the excess, halved after three steps without a
        // better bound. Prices at zero with room to spare stay there.
        if (lower>best_seen) {
            best_seen=lower;
            stale=0U;
        } else if (++stale>=3U) {
            ++halvings;
            stale=0U;
        }
        Cost target=best_upper<infinite?best_upper:add_capped(std::max<Cost>(lower,0),std::max<Cost>(gap,std::max<Cost>(lower,0)/8));
        if (target<=lower) target=lower+gap;
        Cost norm=0;
        for (std::uint32_t p=0U;p<points;++p) {
            if (!contested[p]) continue;
            const Cost excess=load[p]-problem.budget[p];
            if (excess<0 && lambda[p]==0) continue;
            norm+=excess*excess;
        }
        for (std::size_t g=0U;g<problem.grandchildren.size();++g) {
            const Cost excess=static_cast<Cost>(through[g])-static_cast<Cost>(chosen[g]);
            if (excess<0 && mu[g]==0) continue;
            norm+=excess*excess;
        }
        if (norm==0) break;
        const Cost distance=target-lower;
        const Cost divisor=norm<<std::min(halvings,30U);
        for (std::uint32_t p=0U;p<points;++p) {
            if (!contested[p]) continue;
            const Cost excess=load[p]-problem.budget[p];
            const Cost delta=(distance*excess)/divisor;
            lambda[p]=std::max<Cost>(0,std::min<Cost>(Cost{1}<<24U,lambda[p]+delta));
        }
        for (std::size_t g=0U;g<problem.grandchildren.size();++g) {
            const Cost excess=static_cast<Cost>(through[g])-static_cast<Cost>(chosen[g]);
            const Cost delta=(distance*excess)/divisor;
            mu[g]=std::max<Cost>(0,std::min<Cost>(Cost{1}<<24U,mu[g]+delta));
        }
    }
    // Every cost is at least minus the definitions that may be dropped, so
    // that bounds the least cost too.
    Cost least=0;
    for (const Value& value : problem.values) {
        for (const Place& place : value.places) {
            if (droppable_place(value,place)) least-=place.drop;
        }
    }
    if (best_lower<least) best_lower=least;
    plan.lower=best_lower;
    if (best_upper>=infinite) {
        plan.feasible=false;
        return plan;
    }
    best_upper=std::min(best_upper,improve(problem,best_labels,best_through));
    plan.feasible=true;
    plan.upper=best_upper;
    plan.in_register=best_labels.in_register;
    plan.invalid=best_labels.invalid;
    plan.through_units=best_through;
    return plan;
}
} // namespace stx_budget
