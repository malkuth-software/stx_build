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
constexpr std::uint32_t unreached=0xffffffffU;
// Points are bucketed in groups of this many for the repair's search of
// the places that cover a point.
constexpr std::uint32_t bucket_points=64U;

[[nodiscard]] Cost add_capped(const Cost a,const Cost b) noexcept {
    const Cost sum=a+b;
    return sum>infinite?infinite:sum;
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

// One value's graph for a minimum cut: label 1 (in a register, or memory
// invalid) is the sink's side. The edges from the source to each place's
// register node carry its price; they alone change between steps, and the
// next cut starts from the last flow (Kohli and Torr): where a price falls
// below its edge's flow, the edge keeps the flow and the difference goes to
// the node's edge to the sink and to a constant.
class Cut final {
public:
    void build(const Value& value);
    void price(const std::vector<Cost>& sums,const std::vector<Cost>& mu,const Value& value);
    void flow();
    [[nodiscard]] Cost energy() const noexcept { return total_>=infinite?infinite:total_-constant_; }
    [[nodiscard]] bool feasible() const noexcept { return total_<infinite; }
    void labels(std::vector<std::uint8_t>& in_register,std::vector<std::uint8_t>& invalid);

private:
    void add(std::uint32_t from,std::uint32_t to,Cost capacity);
    [[nodiscard]] bool levels();
    [[nodiscard]] Cost augment();

    std::vector<Pending> pending_{};
    std::vector<std::uint32_t> first_{};
    std::vector<Arc> arcs_{};
    // Per place: the arc from the source carrying the price, its reverse,
    // the arc to the sink, and the price it was last given.
    std::vector<std::uint32_t> priced_{};
    std::vector<std::uint32_t> drained_{};
    std::vector<Cost> nominal_{};
    std::vector<std::uint32_t> level_{};
    std::vector<std::uint32_t> next_{};
    std::vector<std::uint32_t> stack_{};
    std::vector<std::uint32_t> queue_{};
    Cost total_{};
    Cost constant_{};
    std::uint32_t nodes_{};
};

void Cut::add(const std::uint32_t from,const std::uint32_t to,const Cost capacity) {
    Pending edge{};
    edge.from=from;
    edge.to=to;
    edge.capacity=capacity>infinite?infinite:capacity;
    pending_.push_back(edge);
}

void Cut::build(const Value& value) {
    const std::uint32_t places=static_cast<std::uint32_t>(value.places.size());
    nodes_=2U+2U*places;
    pending_.clear();
    std::vector<std::uint32_t> priced_pending(places,0U);
    std::vector<std::uint32_t> drained_pending(places,0U);
    for (std::uint32_t e=0U;e<places;++e) {
        const Place& place=value.places[e];
        const std::uint32_t reg=register_node(e);
        const std::uint32_t inv=invalid_node(e);
        priced_pending[e]=static_cast<std::uint32_t>(pending_.size());
        add(source,reg,0);
        drained_pending[e]=static_cast<std::uint32_t>(pending_.size());
        const bool must=place.use || place.def || place.fixed_register==1;
        add(reg,sink,must?infinite:0);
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
    std::vector<std::uint32_t> fill(count.begin(),count.end()-1);
    std::vector<std::uint32_t> placed(pending_.size(),0U);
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
        placed[k]=forward;
    }
    priced_.assign(places,0U);
    drained_.assign(places,0U);
    for (std::uint32_t e=0U;e<places;++e) {
        priced_[e]=placed[priced_pending[e]];
        drained_[e]=placed[drained_pending[e]];
    }
    nominal_.assign(places,0);
    level_.assign(nodes_,unreached);
    next_.assign(nodes_,0U);
    total_=0;
    constant_=0;
    pending_.clear();
}

void Cut::price(const std::vector<Cost>& sums,const std::vector<Cost>& mu,const Value& value) {
    const std::uint32_t places=static_cast<std::uint32_t>(value.places.size());
    for (std::uint32_t e=0U;e<places;++e) {
        const Place& place=value.places[e];
        Cost wanted=0;
        if (place.count) {
            const Cost span=sums[place.first+place.count]-sums[place.first];
            wanted=span;
        }
        for (std::uint32_t k=place.grand_first;k<place.grand_first+place.grand_count;++k)
            wanted=add_capped(wanted,mu[value.grand[k]]);
        wanted=wanted>=infinite?infinite:wanted*static_cast<Cost>(value.width);
        if (wanted>infinite) wanted=infinite;
        Arc& forward=arcs_[priced_[e]];
        const Cost carried=arcs_[forward.reverse].capacity;
        if (wanted>=carried) {
            forward.capacity=wanted-carried;
            nominal_[e]=wanted;
            continue;
        }
        // The flow stays; the edge's capacity rises back to it, and the same
        // amount is added to the edge to the sink and to the constant.
        const Cost excess=carried-wanted;
        forward.capacity=0;
        nominal_[e]=carried;
        Arc& drain=arcs_[drained_[e]];
        drain.capacity=add_capped(drain.capacity,excess);
        constant_+=excess;
    }
}

bool Cut::levels() {
    std::fill(level_.begin(),level_.end(),unreached);
    queue_.clear();
    level_[source]=0U;
    queue_.push_back(source);
    std::size_t head=0U;
    while (head<queue_.size()) {
        const std::uint32_t v=queue_[head];
        ++head;
        for (std::uint32_t a=first_[v];a<first_[v+1U];++a) {
            const Arc& arc=arcs_[a];
            if (arc.capacity<=0 || level_[arc.to]!=unreached) continue;
            level_[arc.to]=level_[v]+1U;
            queue_.push_back(arc.to);
        }
    }
    return level_[sink]!=unreached;
}

// One blocking flow in the level graph, by an explicit stack of arcs.
Cost Cut::augment() {
    Cost pushed=0;
    for (std::uint32_t v=0U;v<nodes_;++v) next_[v]=first_[v];
    stack_.clear();
    std::uint32_t at=source;
    for (;;) {
        if (at==sink) {
            Cost least=infinite;
            for (const std::uint32_t a : stack_) least=std::min(least,arcs_[a].capacity);
            std::size_t cut_at=stack_.size();
            for (std::size_t k=0U;k<stack_.size();++k) {
                Arc& arc=arcs_[stack_[k]];
                arc.capacity-=least;
                Arc& back=arcs_[arc.reverse];
                back.capacity=add_capped(back.capacity,least);
                if (arc.capacity==0 && cut_at==stack_.size()) cut_at=k;
            }
            pushed=add_capped(pushed,least);
            if (least>=infinite) return infinite;
            stack_.resize(cut_at);
            at=stack_.empty()?source:arcs_[stack_.back()].to;
            continue;
        }
        bool moved=false;
        while (next_[at]<first_[at+1U]) {
            const Arc& arc=arcs_[next_[at]];
            if (arc.capacity>0 && level_[arc.to]==level_[at]+1U) {
                stack_.push_back(next_[at]);
                at=arc.to;
                moved=true;
                break;
            }
            ++next_[at];
        }
        if (moved) continue;
        level_[at]=unreached;
        if (stack_.empty()) break;
        const std::uint32_t back=stack_.back();
        stack_.pop_back();
        at=arcs_[arcs_[back].reverse].to;
        ++next_[at];
    }
    return pushed;
}

void Cut::flow() {
    while (total_<infinite && levels()) {
        const Cost pushed=augment();
        total_=add_capped(total_,pushed);
        if (pushed==0) break;
    }
}

void Cut::labels(std::vector<std::uint8_t>& in_register,std::vector<std::uint8_t>& invalid) {
    std::fill(level_.begin(),level_.end(),unreached);
    queue_.clear();
    level_[source]=0U;
    queue_.push_back(source);
    std::size_t head=0U;
    while (head<queue_.size()) {
        const std::uint32_t v=queue_[head];
        ++head;
        for (std::uint32_t a=first_[v];a<first_[v+1U];++a) {
            const Arc& arc=arcs_[a];
            if (arc.capacity<=0 || level_[arc.to]!=unreached) continue;
            level_[arc.to]=0U;
            queue_.push_back(arc.to);
        }
    }
    const std::uint32_t places=(nodes_-2U)/2U;
    in_register.assign(places,0U);
    invalid.assign(places,0U);
    for (std::uint32_t e=0U;e<places;++e) {
        in_register[e]=level_[register_node(e)]==unreached?1U:0U;
        invalid[e]=level_[invalid_node(e)]==unreached?1U:0U;
    }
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

// The value solved alone at the current prices with these places lowered.
[[nodiscard]] bool resolve(const Value& value,const std::vector<Cost>& sums,const std::vector<Cost>& mu,
                           std::vector<std::uint8_t>& in_register,std::vector<std::uint8_t>& invalid) {
    Cut cut{};
    cut.build(value);
    cut.price(sums,mu,value);
    cut.flow();
    if (!cut.feasible()) return false;
    cut.labels(in_register,invalid);
    return true;
}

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

void consider(std::vector<Value>& values,const Labels& labels,const std::vector<Cost>& sums,const std::vector<Cost>& mu,
              const std::uint32_t v,const std::uint32_t e,Lowering& best) {
    (void)sums;
    (void)mu;
    const Value& value=values[v];
    const Place& place=value.places[e];
    if (!labels.in_register[v][e] || place.use || place.def || place.fixed_register==1 || place.lowered) return;
    const Cost delta=estimate(value,labels,v,e);
    if (best.found && (delta>best.delta || (delta==best.delta && (v>best.value || (v==best.value && e>=best.place))))) return;
    best.found=true;
    best.value=v;
    best.place=e;
    best.delta=delta;
}

// The chosen lowering, cut exactly; false if the value cannot take it.
[[nodiscard]] bool apply(std::vector<Value>& values,Labels& labels,const std::vector<Cost>& sums,const std::vector<Cost>& mu,
                         Lowering& best) {
    Value& value=values[best.value];
    value.places[best.place].lowered=true;
    if (!resolve(value,sums,mu,best.in_register,best.invalid)) {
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
                          std::vector<std::uint32_t>& through) {
    std::vector<Cost> load(problem.points,0);
    through.assign(problem.grandchildren.size(),0U);
    for (std::size_t v=0U;v<values.size();++v) add_load(values[v],labels.in_register[v],load,through,1);
    std::size_t rounds=0U;
    std::size_t limit=0U;
    for (const Value& value : values) limit+=value.places.size();
    limit=2U*limit+16U;
    for (;;) {
        bool changed=false;
        for (std::uint32_t p=0U;p<problem.points;++p) {
            while (load[p]>problem.budget[p]) {
                if (++rounds>limit) return false;
                Lowering best{};
                const std::uint32_t k=p/bucket_points;
                for (std::uint32_t at=coverage.first[k];at<coverage.first[k+1U];++at) {
                    const std::uint32_t v=coverage.value[at];
                    const std::uint32_t e=coverage.place[at];
                    const Place& place=values[v].places[e];
                    if (p<place.first || p>=place.first+place.count) continue;
                    consider(values,labels,sums,mu,v,e,best);
                }
                if (!best.found) return false;
                add_load(values[best.value],labels.in_register[best.value],load,through,-1);
                const bool taken=apply(values,labels,sums,mu,best);
                add_load(values[best.value],labels.in_register[best.value],load,through,1);
                if (!taken) return false;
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
                        if (passes) consider(values,labels,sums,mu,v,e,best);
                    }
                }
                if (!best.found) return false;
                add_load(values[best.value],labels.in_register[best.value],load,through,-1);
                const bool taken=apply(values,labels,sums,mu,best);
                add_load(values[best.value],labels.in_register[best.value],load,through,1);
                if (!taken) return false;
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
            for (std::uint32_t p=place.first;p<place.first+place.count;++p) load[p]+=static_cast<Cost>(value.width);
        }
    }
}

Plan solve(const Problem& problem,const Settings& settings,std::vector<Cost>& lambda,std::vector<Cost>& mu) {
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
    std::vector<Cut> cuts(problem.values.size());
    for (std::size_t v=0U;v<problem.values.size();++v) cuts[v].build(problem.values[v]);
    std::vector<Value> working=problem.values;
    Coverage coverage{};
    cover(problem,coverage);
    const Cost gap=least_change(problem);
    Labels labels{};
    labels.in_register.resize(problem.values.size());
    labels.invalid.resize(problem.values.size());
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
            cuts[v].price(sums,mu,problem.values[v]);
            cuts[v].flow();
            if (!cuts[v].feasible()) {
                solvable=false;
                break;
            }
            total=add_capped(total,cuts[v].energy());
            cuts[v].labels(labels.in_register[v],labels.invalid[v]);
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
            if (repair(problem,working,trial,sums,mu,coverage,units)) {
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
    // Every cost is at least zero, so zero bounds the least cost too.
    if (best_lower<0) best_lower=0;
    plan.lower=best_lower;
    if (best_upper>=infinite) {
        plan.feasible=false;
        return plan;
    }
    plan.feasible=true;
    plan.upper=best_upper;
    plan.in_register=best_labels.in_register;
    plan.invalid=best_labels.invalid;
    plan.through_units=best_through;
    return plan;
}
} // namespace stx_budget
