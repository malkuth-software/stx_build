#include "fence_graph.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace stx_fences {
namespace {
using stx_priroda::Budget;
using stx_priroda::Site;
using stx_priroda::dispatch::Candidate;
using stx_priroda::dispatch::Dates;
using stx_priroda::dispatch::Priority;
using stx_priroda::dispatch::Ready;
using stx_priroda::dispatch::ReadyRow;
using stx_priroda::dispatch::Residency;
using stx_priroda::dispatch::Service;
using stx_priroda::dispatch::Version;
constexpr std::size_t widest=8U;

struct ByTarget {
    [[nodiscard]] bool operator()(const Edge& a,const Edge& b) const noexcept {
        if (a.to!=b.to) return a.to<b.to;
        if (a.from!=b.from) return a.from<b.from;
        return a.wait && !b.wait;
    }
};

struct BySource {
    [[nodiscard]] bool operator()(const Edge& a,const Edge& b) const noexcept {
        if (a.from!=b.from) return a.from<b.from;
        return a.to<b.to;
    }
};

struct SamePair {
    [[nodiscard]] bool operator()(const Edge& a,const Edge& b) const noexcept {
        const bool same=a.from==b.from && a.to==b.to;
        return same;
    }
};

void adjust(Pressure& live,const Bank bank,const bool add) {
    if (bank==Bank::none) return;
    stx_priroda::Count& slot=bank==Bank::integer ? live.integer
                            : bank==Bank::vector ? live.vector : live.unresolved;
    if (add) ++slot;
    else --slot;
}

[[nodiscard]] Bank bank_of(const Graph& graph,const Index value) {
    const std::size_t inputs=graph.inputs.size();
    if (value<inputs) return graph.inputs[value];
    return graph.nodes[value-inputs].result;
}

[[nodiscard]] Tick safe_add(const Tick a,const Tick b) {
    if (a>std::numeric_limits<Tick>::max()-b) throw std::overflow_error("weighted ticks");
    return a+b;
}

[[nodiscard]] Tick safe_product(const Tick a,const Tick b) {
    if (a!=0U && b>std::numeric_limits<Tick>::max()/a) throw std::overflow_error("weighted ticks");
    return a*b;
}

// The preceding starts, one tick later, oldest first.
struct Slots {
    std::array<Tick,widest> next{};
    std::size_t width{};
    std::size_t oldest{};
    explicit Slots(const std::size_t count) : width(count) {
        if (count==0U || count>widest) throw std::invalid_argument("issue width");
    }
    void take(const Tick start) noexcept {
        next[oldest]=start+1U;
        oldest=(oldest+1U)%width;
    }
    void reset() noexcept { next.fill(0U); }
};

struct Timeline {
    std::vector<Tick> start{};
    std::vector<Tick> finish{};
    std::vector<Tick> homes{};
};

// Starts never go backward. This is the encoder's forward sweep with memory
// order, calls and control expressed as edges and node properties.
void replay(const Graph& graph,const std::span<const Index> order,const Budget limits,
            const bool longest,Timeline& line) {
    const std::size_t count=graph.nodes.size();
    line.start.assign(count,0U);
    line.finish.assign(count,0U);
    line.homes.assign(graph.leave.size(),0U);
    Slots issue(limits.issue);
    Slots memory(limits.memory);
    Slots product(1U);
    Tick now=0U;
    Tick gate=0U;
    Tick completion=0U;
    for (const Index id : order) {
        const Node& node=graph.nodes[id];
        if (node.absent) continue;
        Tick start=std::max(now,gate);
        if (node.drain) {
            start=std::max(start,completion);
        } else if (node.issues) {
            start=std::max(start,issue.next[issue.oldest]);
            if (node.lane==Lane::memory) start=std::max(start,memory.next[memory.oldest]);
            if (node.lane==Lane::product) start=std::max(start,product.next[product.oldest]);
        }
        for (const Edge& edge : graph.into(id)) {
            if (edge.wait) start=std::max(start,line.finish[edge.from]);
        }
        const Tick end=start+(longest ? node.longest : node.charge);
        line.start[id]=start;
        line.finish[id]=end;
        now=start;
        if (node.drain) {
            now=end;
            issue.reset();
            memory.reset();
            product.reset();
        } else if (node.issues) {
            issue.take(start);
            if (node.lane==Lane::memory) memory.take(start);
            if (node.lane==Lane::product) product.take(start);
            now=std::max(now,start+node.busy);
        }
        if (node.gate) gate=end;
        completion=std::max(completion,end);
        line.homes[node.home]=std::max(line.homes[node.home],end);
    }
}

// An exit needs every result of its own and earlier blocks. Work hoisted
// from later blocks has already cost it issue slots and nothing waits for it.
[[nodiscard]] Tick weigh(const Graph& graph,const Timeline& line,const bool longest,
                         std::vector<Tick>& exits) {
    std::vector<Tick> child(graph.leave.size(),0U);
    for (const Node& node : graph.nodes) {
        if (!node.absent) child[node.home]+=longest ? node.longest_child : node.child;
    }
    exits.clear();
    Tick latest=0U;
    Tick inside=0U;
    Tick total=0U;
    for (std::size_t i=0U;i<graph.leave.size();++i) {
        latest=std::max(latest,line.homes[i]);
        inside+=child[i];
        exits.push_back(latest);
        if (latest<inside) throw std::logic_error("callee time exceeds its caller");
        total=safe_add(total,safe_product(graph.leave[i],latest-inside));
    }
    return total;
}

[[nodiscard]] bool keeps(const Graph& graph,const std::span<const Index> order) {
    const std::size_t count=graph.nodes.size();
    if (order.size()!=count) return false;
    std::vector<Index> place(count,none);
    for (std::size_t k=0U;k<count;++k) {
        const Index id=order[k];
        if (id>=count || place[id]!=none) return false;
        place[id]=static_cast<Index>(k);
    }
    for (const Edge& edge : graph.edges) {
        if (place[edge.from]>=place[edge.to]) return false;
    }
    // Between two fixed nodes the same set of nodes must remain.
    std::size_t first=0U;
    for (std::size_t k=0U;k<=count;++k) {
        if (k<count && !graph.nodes[k].fixed) continue;
        if (k<count && place[k]!=k) return false;
        for (std::size_t j=first;j<k;++j) {
            if (place[j]<first || place[j]>=k) return false;
        }
        first=k+1U;
    }
    return true;
}

[[nodiscard]] Pressure occupancy(const Graph& graph,const std::span<const Index> order) {
    const std::size_t inputs=graph.inputs.size();
    std::vector<Index> readers(inputs+graph.nodes.size(),0U);
    for (const Index value : graph.reads) ++readers[value];
    Pressure live{};
    for (std::size_t v=0U;v<inputs;++v) {
        if (readers[v]!=0U || graph.exported[v]!=0U) adjust(live,graph.inputs[v],true);
    }
    Pressure peak=live;
    for (const Index id : order) {
        for (const Index value : graph.operands(id)) {
            --readers[value];
            if (readers[value]==0U && graph.exported[value]==0U) adjust(live,bank_of(graph,value),false);
        }
        const std::size_t own=inputs+id;
        if (readers[own]!=0U || graph.exported[own]!=0U) adjust(live,graph.nodes[id].result,true);
        peak.integer=std::max(peak.integer,live.integer);
        peak.vector=std::max(peak.vector,live.vector);
        peak.unresolved=std::max(peak.unresolved,live.unresolved);
    }
    return peak;
}

struct Policy {
    // Never open a value above the budget while another choice exists.
    bool strict_storage{};
    // Hoisted work takes a slot only when nothing earlier can use it.
    bool own_block_first{};
};

struct Offer {
    Priority priority{};
    Index home{};
    bool excess{};
};

[[nodiscard]] bool preferred(const Offer& a,const Offer& b,const Policy policy) {
    if (policy.strict_storage && a.excess!=b.excess) return !a.excess;
    if (policy.own_block_first) {
        if (a.priority.launch!=b.priority.launch) return a.priority.launch<b.priority.launch;
        if (a.home!=b.home) return a.home<b.home;
    }
    return a.priority.before(b.priority);
}

// Reused storage for one window at a time.
class Finder final {
public:
    Finder(const Graph& graph,const Rule& rule) :
        graph_(graph),rule_(rule),limits_(stx_priroda::budget(rule.architecture)),
        local_(graph.nodes.size(),none),version_(graph.inputs.size()+graph.nodes.size(),none) {}

    // Proposes an order for positions first to last of the current plan.
    void propose(const std::span<const Index> current,const Timeline& line,const std::size_t first,
                 const std::size_t last,const Policy policy,std::vector<Index>& output) {
        output.assign(current.begin(),current.end());
        collect(current,first,last);
        std::size_t at=first;
        for (const Index id : skipped_) {
            output[at]=id;
            ++at;
        }
        if (members_.empty()) return;
        Tick base=0U;
        if (first!=0U) {
            const Index before=current[first-1U];
            base=graph_.nodes[before].drain ? line.finish[before] : line.start[before];
        }
        Ready clock(rule_.architecture,rows_);
        link(clock,line,base);
        account(current,first,last);
        dispatch(clock,policy,output,at);
        for (const Index id : members_) local_[id]=none;
    }
private:
    const Graph& graph_;
    const Rule rule_;
    const Budget limits_;
    std::vector<Index> local_{};
    std::vector<Index> version_{};
    std::vector<Index> members_{};
    std::vector<Index> skipped_{};
    std::vector<Index> touched_{};
    std::vector<Index> waiting_{};
    std::vector<Index> queue_{};
    std::vector<ReadyRow> rows_{};
    Residency ledger_{};

    // Local numbers follow the incoming order, which decides exact ties.
    void collect(const std::span<const Index> current,const std::size_t first,const std::size_t last) {
        members_.clear();
        skipped_.clear();
        rows_.clear();
        for (std::size_t k=first;k<last;++k) {
            const Index id=current[k];
            if (graph_.nodes[id].absent) skipped_.push_back(id);
            else members_.push_back(id);
        }
        std::sort(members_.begin(),members_.end());
        for (std::size_t k=0U;k<members_.size();++k) {
            const Node& node=graph_.nodes[members_[k]];
            local_[members_[k]]=static_cast<Index>(k);
            const Tick bounded=std::clamp<Tick>(node.charge,1U,Tick{1U}<<20U);
            rows_.push_back(ReadyRow{Service{node.lane,static_cast<stx_priroda::Count>(bounded),0U,0U}});
        }
    }

    void link(Ready& clock,const Timeline& line,const Tick base) {
        waiting_.assign(members_.size(),0U);
        for (std::size_t k=members_.size();k!=0U;--k) {
            const Index site=static_cast<Index>(k-1U);
            for (const Edge& edge : graph_.out_of(members_[site])) {
                const Index target=local_[edge.to];
                if (target!=none && edge.wait) clock.follow(Site{site},Site{target});
            }
        }
        for (std::size_t k=0U;k<members_.size();++k) {
            const Index site=static_cast<Index>(k);
            for (const Edge& edge : graph_.into(members_[k])) {
                if (local_[edge.from]!=none) {
                    ++waiting_[k];
                } else if (edge.wait && line.finish[edge.from]>base) {
                    const Tick date=line.finish[edge.from]-base;
                    clock.release(Site{site},Dates{date,date});
                }
            }
        }
    }

    [[nodiscard]] Version name(const Index value) {
        if (version_[value]==none) {
            version_[value]=ledger_.incoming(bank_of(graph_,value)).index;
            touched_.push_back(value);
        }
        return Version{version_[value]};
    }

    // Values that cross the whole window without a use in it are carried.
    void account(const std::span<const Index> current,const std::size_t first,const std::size_t last) {
        const std::size_t inputs=graph_.inputs.size();
        const std::size_t values=inputs+graph_.nodes.size();
        std::vector<unsigned char> before(values,0U);
        std::vector<unsigned char> inside(values,0U);
        std::vector<unsigned char> after(graph_.exported);
        std::fill_n(before.begin(),inputs,static_cast<unsigned char>(1U));
        for (std::size_t k=0U;k<first;++k) before[inputs+current[k]]=1U;
        std::size_t operands=0U;
        for (std::size_t k=first;k<last;++k) {
            for (const Index value : graph_.operands(current[k])) {
                inside[value]=1U;
                ++operands;
            }
        }
        for (std::size_t k=last;k<current.size();++k) {
            for (const Index value : graph_.operands(current[k])) after[value]=1U;
        }
        Pressure through{};
        for (std::size_t v=0U;v<values;++v) {
            const Bank bank=bank_of(graph_,static_cast<Index>(v));
            if (before[v]!=0U && after[v]!=0U && inside[v]==0U) adjust(through,bank,true);
        }
        for (const Index value : touched_) version_[value]=none;
        touched_.clear();
        const std::size_t capacity=operands+2U*members_.size()+1U;
        ledger_.reset(rule_.architecture,static_cast<stx_priroda::Count>(members_.size()),
                      static_cast<stx_priroda::Count>(capacity),through);
        for (std::size_t k=0U;k<members_.size();++k) {
            const Index id=members_[k];
            if (graph_.nodes[id].result==Bank::none) continue;
            const Index value=static_cast<Index>(inputs+id);
            version_[value]=ledger_.define(Site{static_cast<Index>(k)},graph_.nodes[id].result).index;
            touched_.push_back(value);
        }
        for (std::size_t k=0U;k<members_.size();++k) {
            for (const Index value : graph_.operands(members_[k])) {
                const Version version=name(value);
                ledger_.read(Site{static_cast<Index>(k)},version);
            }
        }
        for (const Index value : touched_) {
            if (after[value]!=0U) ledger_.retain(Version{version_[value]});
        }
        ledger_.start();
    }

    void dispatch(Ready& clock,const Policy policy,std::vector<Index>& output,std::size_t at) {
        queue_.clear();
        for (std::size_t k=0U;k<members_.size();++k) {
            if (waiting_[k]==0U) queue_.push_back(static_cast<Index>(k));
        }
        std::size_t issued=0U;
        Tick tick=0U;
        std::size_t used=0U;
        while (!queue_.empty()) {
            const std::size_t busy=used;
            const Tick now=tick;
            for (const Index site : queue_) {
                // A drain cannot start before everything outstanding ends.
                if (graph_.nodes[members_[site]].drain) clock.release(Site{site},clock.finish());
            }
            std::size_t take=choose(clock,policy,none);
            const Tick launches=offer(clock,queue_[take]).priority.launch;
            const std::size_t taken=launches==now ? busy : 0U;
            if (graph_.nodes[members_[queue_[take]]].gate && taken+2U<=limits_.issue) {
                // Starts after a branch wait for it. A spare slot in the same
                // tick goes first and does not delay the branch.
                const std::size_t filler=choose(clock,policy,queue_[take]);
                if (filler!=take && offer(clock,queue_[filler]).priority.launch==launches) take=filler;
            }
            tick=launches;
            used=taken+1U;
            const Index site=queue_[take];
            queue_[take]=queue_.back();
            queue_.pop_back();
            const Node& node=graph_.nodes[members_[site]];
            const Dates done=clock.issue(Site{site});
            const Dates launch=clock.launched();
            ledger_.issue(Site{site},launch);
            output[at]=members_[site];
            ++at;
            ++issued;
            waiting_[site]=none;
            if (node.gate || node.drain || node.busy!=0U) hold(clock,node,launch,done);
            for (const Edge& edge : graph_.out_of(members_[site])) {
                const Index target=local_[edge.to];
                if (target==none) continue;
                if (edge.wait) clock.release(Site{target},done);
                --waiting_[target];
                if (waiting_[target]==0U) queue_.push_back(target);
            }
        }
        if (issued!=members_.size()) throw std::logic_error("window graph has a cycle");
    }

    // The preferred queue position. One site may be left out of the choice.
    [[nodiscard]] std::size_t choose(const Ready& clock,const Policy policy,const Index except) const {
        std::size_t take=queue_.size();
        std::size_t first=0U;
        Offer best{};
        for (std::size_t p=0U;p<queue_.size();++p) {
            if (queue_[p]==except) {
                first=p;
                continue;
            }
            const Offer other=offer(clock,queue_[p]);
            if (take!=queue_.size() && !preferred(other,best,policy)) continue;
            best=other;
            take=p;
        }
        return take==queue_.size() ? first : take;
    }

    // A branch, a drain or a busy callee holds every start that comes after it.
    void hold(Ready& clock,const Node& node,const Dates launch,const Dates done) {
        Dates until{launch.minimum+node.busy,launch.padded+node.busy};
        if (node.gate || node.drain) until=done;
        for (std::size_t k=0U;k<members_.size();++k) {
            if (waiting_[k]!=none) clock.release(Site{static_cast<Index>(k)},until);
        }
    }

    [[nodiscard]] Offer offer(const Ready& clock,const Index site) const {
        const bool excess=!rule_.unlimited && ledger_.opens_excess(Site{site});
        const Priority priority=clock.price(Candidate{Site{site},excess,false});
        const Offer result{priority,graph_.nodes[members_[site]].home,excess};
        return result;
    }
};

struct Longer {
    const std::vector<Tick>& tail;
    [[nodiscard]] bool operator()(const Index a,const Index b) const noexcept {
        if (tail[a]!=tail[b]) return tail[a]>tail[b];
        return a<b;
    }
};

// Of the first k starts with at least this much work behind them, one starts
// no earlier than (k-1)/width. The same holds for each port.
[[nodiscard]] Tick region_floor(const Graph& graph,const std::vector<Index>& members,
                                const std::vector<Tick>& tail,const Budget limits) {
    std::vector<Index> sorted(members);
    std::sort(sorted.begin(),sorted.end(),Longer{tail});
    Tick finish=0U;
    Tick issued=0U;
    Tick memory=0U;
    Tick product=0U;
    for (const Index id : sorted) {
        const Node& node=graph.nodes[id];
        Tick release=0U;
        if (node.issues) {
            release=issued/limits.issue;
            ++issued;
            if (node.lane==Lane::memory) {
                release=std::max(release,memory/limits.memory);
                ++memory;
            }
            if (node.lane==Lane::product) {
                release=std::max(release,product);
                ++product;
            }
        }
        finish=std::max(finish,release+tail[id]);
    }
    return finish;
}

[[nodiscard]] Tick exit_floor(const Graph& graph,const Index last_home,const Budget limits) {
    const std::size_t count=graph.nodes.size();
    std::vector<Index> region(count,none);
    Index current=0U;
    for (std::size_t k=0U;k<count;++k) {
        const Node& node=graph.nodes[k];
        if (node.absent || node.home>last_home) continue;
        if (node.drain) current+=static_cast<Index>(node.fixed);
        else region[k]=current;
    }
    std::vector<Tick> tail(count,0U);
    for (std::size_t k=count;k!=0U;--k) {
        const Index id=static_cast<Index>(k-1U);
        if (region[id]==none) continue;
        const Tick own=graph.nodes[id].charge;
        tail[id]=own;
        for (const Edge& edge : graph.out_of(id)) {
            if (region[edge.to]!=region[id]) continue;
            const Tick through=edge.wait ? own+tail[edge.to] : tail[edge.to];
            tail[id]=std::max(tail[id],through);
        }
    }
    Tick total=0U;
    Tick child=0U;
    std::vector<Index> members{};
    current=0U;
    for (std::size_t k=0U;k<count;++k) {
        const Node& node=graph.nodes[k];
        if (node.absent || node.home>last_home) continue;
        child+=node.child;
        if (!node.drain) {
            members.push_back(static_cast<Index>(k));
            continue;
        }
        total+=node.charge;
        if (node.fixed) {
            total+=region_floor(graph,members,tail,limits);
            members.clear();
        }
    }
    total+=region_floor(graph,members,tail,limits);
    if (total<child) throw std::logic_error("callee time exceeds the floor");
    return total-child;
}
} // namespace

void Graph::seal() {
    const std::size_t count=nodes.size();
    std::sort(edges.begin(),edges.end(),ByTarget{});
    const std::vector<Edge>::iterator end=std::unique(edges.begin(),edges.end(),SamePair{});
    edges.erase(end,edges.end());
    in_start_.assign(count+1U,0U);
    out_start_.assign(count+1U,0U);
    for (const Edge& edge : edges) {
        if (edge.from>=edge.to || edge.to>=count) throw std::logic_error("edge runs backward");
        ++in_start_[edge.to+1U];
        ++out_start_[edge.from+1U];
    }
    for (std::size_t k=0U;k<count;++k) {
        in_start_[k+1U]+=in_start_[k];
        out_start_[k+1U]+=out_start_[k];
    }
    outward_=edges;
    std::sort(outward_.begin(),outward_.end(),BySource{});
    if (reads_end.size()!=count || exported.size()!=inputs.size()+count || leave.empty())
        throw std::logic_error("incomplete window graph");
}

std::span<const Edge> Graph::into(const Index node) const & {
    const std::span<const Edge> all(edges);
    return all.subspan(in_start_[node],in_start_[node+1U]-in_start_[node]);
}

std::span<const Edge> Graph::out_of(const Index node) const & {
    const std::span<const Edge> all(outward_);
    return all.subspan(out_start_[node],out_start_[node+1U]-out_start_[node]);
}

std::span<const Index> Graph::operands(const Index node) const & {
    const std::span<const Index> all(reads);
    const std::size_t first=node==0U ? 0U : reads_end[node-1U];
    return all.subspan(first,reads_end[node]-first);
}

std::vector<Index> incoming(const Graph& graph) {
    std::vector<Index> order(graph.nodes.size());
    for (std::size_t k=0U;k<order.size();++k) order[k]=static_cast<Index>(k);
    return order;
}

bool legal(const Graph& graph,const std::span<const Index> order) {
    const bool result=keeps(graph,order);
    return result;
}

Cost price(const Graph& graph,const std::span<const Index> order,const Rule& rule) {
    if (!keeps(graph,order)) throw std::logic_error("order breaks a fence");
    const Budget limits=stx_priroda::budget(rule.architecture);
    Cost result{};
    Timeline line{};
    if (graph.bounded) {
        replay(graph,order,limits,true,line);
        result.longest=weigh(graph,line,true,result.exits);
    }
    replay(graph,order,limits,false,line);
    result.weighted=weigh(graph,line,false,result.exits);
    result.peak=occupancy(graph,order);
    return result;
}

Tick floor(const Graph& graph,const Rule& rule) {
    const Budget limits=stx_priroda::budget(rule.architecture);
    Tick total=0U;
    for (std::size_t i=0U;i<graph.leave.size();++i) {
        if (graph.leave[i]==0U) continue;
        const Tick ticks=exit_floor(graph,static_cast<Index>(i),limits);
        total=safe_add(total,safe_product(graph.leave[i],ticks));
    }
    return total;
}

bool improves(const Graph& graph,const Cost& offer,const Cost& current,const Cost& original,
              const Rule& rule) {
    if (offer.weighted>current.weighted) return false;
    if (graph.bounded && offer.longest>current.longest) return false;
    if (rule.frozen_peak) {
        if (offer.peak.integer>current.peak.integer || offer.peak.vector>current.peak.vector ||
            offer.peak.unresolved>current.peak.unresolved) return false;
    } else if (!rule.unlimited) {
        const Budget limits=stx_priroda::budget(rule.architecture);
        if (offer.peak.integer>std::max(limits.integer_values,original.peak.integer) ||
            offer.peak.vector>std::max(limits.vector_values,original.peak.vector) ||
            offer.peak.unresolved>original.peak.unresolved) return false;
    }
    if (rule.every_exit) {
        for (std::size_t i=0U;i<offer.exits.size();++i) {
            if (offer.exits[i]>current.exits[i]) return false;
        }
    }
    const bool falls=offer.weighted<current.weighted ||
                     (graph.bounded && offer.longest<current.longest);
    return falls;
}

Plan improve(const Graph& graph,const Rule& rule,const std::span<const std::vector<Index>> starts) {
    Plan plan{};
    plan.order=incoming(graph);
    plan.cost=price(graph,plan.order,rule);
    const Cost original=plan.cost;
    for (const std::vector<Index>& start : starts) {
        if (start==plan.order || !legal(graph,start)) continue;
        Cost offer=price(graph,start,rule);
        if (!improves(graph,offer,plan.cost,original,rule)) continue;
        plan.order=start;
        plan.cost=std::move(offer);
    }
    const bool trace=graph.leave.size()>1U;
    Finder finder(graph,rule);
    Timeline line{};
    const Budget limits=stx_priroda::budget(rule.architecture);
    replay(graph,plan.order,limits,false,line);
    std::vector<Index> proposal{};
    // First let calls that still drain move between fixed fences, where the
    // contract allows it. Then order the work between the drains.
    for (unsigned pass=0U;pass<2U;++pass) {
        const bool wide=pass==0U;
        bool drains=false;
        std::size_t first=0U;
        for (std::size_t k=0U;k<=plan.order.size();++k) {
            if (k<plan.order.size()) {
                const Node& node=graph.nodes[plan.order[k]];
                drains=drains || (node.drain && !node.fixed);
                if (!node.fixed && (wide || !node.drain)) continue;
            }
            for (unsigned choice=0U;choice<4U && k-first>1U && (drains || !wide);++choice) {
                const Policy policy{(choice&1U)!=0U,(choice&2U)!=0U};
                if ((policy.strict_storage && rule.unlimited) || (policy.own_block_first && !trace)) continue;
                finder.propose(plan.order,line,first,k,policy,proposal);
                if (proposal==plan.order) continue;
                Cost offer=price(graph,proposal,rule);
                if (!improves(graph,offer,plan.cost,original,rule)) continue;
                plan.order=proposal;
                plan.cost=std::move(offer);
                replay(graph,plan.order,limits,false,line);
            }
            first=k+1U;
            drains=false;
        }
    }
    return plan;
}
} // namespace stx_fences
