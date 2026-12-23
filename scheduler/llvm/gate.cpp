#include "gate.hpp"
#include "study.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace stx_gate {
namespace {
using stx_priroda::Bound;
using stx_priroda::Claim;
using stx_priroda::dispatch::Candidate;
using stx_priroda::dispatch::Ready;

void accumulate(Dates& total,const Dates cost) noexcept {
    total.minimum+=cost.minimum;
    total.padded+=cost.padded;
}

// The price of an order in the engine's terms. The padded finish already
// carries the stated delay where there is no upper cost.
[[nodiscard]] Claim claim(const Price& price,const bool bounded) {
    const Tick lower=price.finish.minimum;
    const Bound time=bounded?Bound::within(lower,price.finish.padded-lower):Bound::at_least(lower);
    return Claim{time,price.peak,price.finish.padded};
}

enum class Attempt : std::uint8_t { plan, own_block_first, any_block };

struct ByReader {
    [[nodiscard]] bool operator()(const stx_priroda::stalls::Edge& a,
                                  const stx_priroda::stalls::Edge& b) const noexcept {
        if (a.reader.index!=b.reader.index) return a.reader.index<b.reader.index;
        if (a.value!=b.value) return a.value<b.value;
        return a.holds && !b.holds;
    }
};

// One engine for the thread. What it returns depends on the window alone.
[[nodiscard]] stx_priroda::stalls::Planner& engine() {
    thread_local stx_priroda::stalls::Planner planner{};
    return planner;
}

void raise(Dates& date,const Dates to) noexcept {
    date.minimum=std::max(date.minimum,to.minimum);
    date.padded=std::max(date.padded,to.padded);
}

[[nodiscard]] Count excess(const Count live,const Count limit) noexcept {
    const Count over=std::max(live,limit)-limit;
    return over;
}
} // namespace

Movement compare(const Price& before,const Price& after,const Budget& limits,
                 const bool bounded) noexcept {
    const Count old_integers=excess(before.peak.integer,limits.integer_values);
    const Count old_vectors=excess(before.peak.vector,limits.vector_values);
    const Count integers=excess(after.peak.integer,limits.integer_values);
    const Count vectors=excess(after.peak.vector,limits.vector_values);
    Movement result{};
    result.lower_rose=after.finish.minimum>before.finish.minimum;
    result.lower_fell=after.finish.minimum<before.finish.minimum;
    result.upper_rose=after.finish.padded>before.finish.padded;
    result.upper_fell=bounded && after.finish.padded<before.finish.padded;
    // No budget is known for a value outside both banks. Its earlier
    // peak is the only limit there is, and a fall proves nothing.
    result.live_rose=integers>old_integers || vectors>old_vectors ||
                     after.peak.unresolved>before.peak.unresolved;
    result.live_fell=integers<old_integers || vectors<old_vectors;
    result.work_rose=after.work>before.work;
    result.work_fell=after.work<before.work;
    return result;
}

Verdict judge(const Price& before,const Price& after,const Budget& limits,const bool bounded,
              const bool relief) {
    const Claim old=claim(before,bounded);
    const Claim now=claim(after,bounded);
    const bool later=after.finish.minimum>before.finish.minimum || after.finish.padded>before.finish.padded;
    if (after.work>before.work && !study().raise) return Verdict::rejected;
    if ((later && !relief) || stx_priroda::worsens(old,now,limits)) return Verdict::rejected;
    const bool better=stx_priroda::improves(old,now,limits) || after.work<before.work;
    return better?Verdict::improved:Verdict::equal;
}

void append(Price& total,const Price& next) noexcept {
    accumulate(total.finish,next.finish);
    total.peak.integer=std::max(total.peak.integer,next.peak.integer);
    total.peak.vector=std::max(total.peak.vector,next.peak.vector);
    total.peak.unresolved=std::max(total.peak.unresolved,next.peak.unresolved);
    total.work+=next.work;
}

Verdict both(const Verdict a,const Verdict b) noexcept {
    if (a==Verdict::rejected || b==Verdict::rejected) return Verdict::rejected;
    if (a==Verdict::improved || b==Verdict::improved) return Verdict::improved;
    return Verdict::equal;
}

void merge(Movement& whole,const Movement& part) noexcept {
    whole.lower_rose=whole.lower_rose || part.lower_rose;
    whole.upper_rose=whole.upper_rose || part.upper_rose;
    whole.live_rose=whole.live_rose || part.live_rose;
    whole.lower_fell=whole.lower_fell || part.lower_fell;
    whole.upper_fell=whole.upper_fell || part.upper_fell;
    whole.live_fell=whole.live_fell || part.live_fell;
    whole.work_rose=whole.work_rose || part.work_rose;
    whole.work_fell=whole.work_fell || part.work_fell;
}

void Record::note(const Decision& decision) noexcept {
    ++windows;
    const Movement& moved=decision.movement;
    const bool won=decision.verdict==Verdict::improved;
    const bool lost=decision.verdict==Verdict::rejected;
    improved+=static_cast<Tick>(won);
    rejected+=static_cast<Tick>(lost);
    equal+=static_cast<Tick>(!won && !lost);
    same_order+=static_cast<Tick>(decision.same_order);
    unbounded+=static_cast<Tick>(!decision.bounded);
    relieved+=static_cast<Tick>(won && !moved.lower_fell && !moved.upper_fell);
    rejected_lower+=static_cast<Tick>(lost && moved.lower_rose);
    rejected_upper+=static_cast<Tick>(lost && moved.upper_rose);
    rejected_live+=static_cast<Tick>(lost && moved.live_rose);
    rejected_work+=static_cast<Tick>(lost && moved.work_rose);
    less_work+=static_cast<Tick>(won && moved.work_fell);
    Dates old=decision.before.finish;
    Dates next=decision.proposed.finish;
    if (!decision.bounded) {
        old.padded=0U;
        next.padded=0U;
    }
    accumulate(before,old);
    accumulate(proposed,next);
    accumulate(committed,won?next:old);
    by_picker+=static_cast<Tick>(won && decision.by_picker);
    if (!won || (!moved.lower_rose && !moved.upper_rose)) return;
    ++restored;
    accumulate(restored_cost,Dates{std::max(next.minimum,old.minimum)-old.minimum,
                                   std::max(next.padded,old.padded)-old.padded});
}

void Record::note_single(const Dates cost) noexcept {
    ++singles;
    accumulate(single,cost);
}

void Planner::begin(const Architecture target,const Count sites,const Count operands) {
    if (!sites || sites>stx_priroda::maximum_sites) throw std::invalid_argument("window size");
    target_=target;
    rows_.assign(sites,ReadyRow{});
    nodes_.assign(sites,Node{});
    edges_.clear();
    names_.clear();
    results_.assign(sites,absent);
    reads_.clear();
    live_in_.clear();
    wants_.clear();
    described_.reset(target,sites,operands);
    holds_=false;
    homes_=1U;
    bounded_=true;
    started_=false;
}

bool Planner::require(const Site from,const Site to,const bool completion) {
    if (from.index>=to.index || to.index>=nodes_.size()) return false;
    if (edges_.size()>=absent) throw std::length_error("window edges");
    const Count id=static_cast<Count>(edges_.size());
    Node& producer=nodes_[from.index];
    edges_.push_back(Edge{to.index,producer.head,completion});
    producer.head=id;
    ++nodes_[to.index].dependencies;
    // To the engine every edge also carries the producer's delay. It has
    // no edge that only orders. That can cost a better proposal, never a
    // legal one, and the price of what it proposes is taken here.
    if (source_==Source::planner) reads_.push_back(stx_priroda::stalls::Edge{from.index,to,false});
    return true;
}

Version Planner::incoming(const Bank bank) {
    const Version version=described_.incoming(bank);
    const Count value=static_cast<Count>(nodes_.size()+live_in_.size());
    names_.push_back(Name{value,bank,true,false});
    live_in_.push_back(stx_priroda::stalls::LiveIn{bank,Dates{}});
    return version;
}

Version Planner::define(const Site site,const Bank bank) {
    const Version version=described_.define(site,bank);
    names_.push_back(Name{site.index,bank,false,false});
    return version;
}

void Planner::use(const Version value) {
    Name& name=names_[value.index];
    if (name.value>=nodes_.size() || name.holds || results_[name.value]!=absent) return;
    // The first result anyone reads is the one the engine keeps in a
    // register. A site with more shows the engine too few live values.
    results_[name.value]=value.index;
    name.holds=true;
}

void Planner::read(const Site site,const Version value) {
    described_.read(site,value);
    use(value);
    const Name& name=names_[value.index];
    if (source_==Source::planner) reads_.push_back(stx_priroda::stalls::Edge{name.value,site,name.holds});
}

void Planner::retain(const Version value) {
    described_.retain(value);
    use(value);
    names_[value.index].kept=true;
}

void Planner::drain(const Site site) noexcept {
    nodes_[site.index].drains=true;
    holds_=true;
}

void Planner::branch(const Site site) noexcept {
    nodes_[site.index].branches=true;
    holds_=true;
}

void Planner::unbounded(const Site site) noexcept {
    nodes_[site.index].endless=true;
    bounded_=false;
}

// The stated long delay: each integer register can cover one known service while an
// unbounded delay lasts, so this is about the longest one an order could
// still hide. A longer one adds its excess to every order alike.
void Planner::stand_in() {
    if (bounded_) return;
    Tick longest=1U;
    for (std::size_t k=0U;k<rows_.size();++k) {
        const Service& known=rows_[k].service;
        if (!nodes_[k].endless) longest=std::max(longest,Tick{known.minimum}+known.padding);
    }
    const Budget limits=stx_priroda::budget(target_);
    const Tick most=std::numeric_limits<Count>::max();
    const Count delay=static_cast<Count>(std::min(most,longest*limits.integer_values));
    for (std::size_t k=0U;k<rows_.size();++k) {
        Service& known=rows_[k].service;
        if (nodes_[k].endless) known.padding=std::max(known.padding,delay);
    }
}

void Planner::home(const Site site,const Count block) {
    if (block>=nodes_.size()) throw std::invalid_argument("window block");
    nodes_[site.index].home=block;
    homes_=std::max(homes_,block+1U);
}

void Planner::follow(Ready& clock) const noexcept {
    for (std::size_t k=nodes_.size();k!=0U;--k) {
        const Site site{static_cast<Count>(k-1U)};
        for (Count j=nodes_[site.index].head;j!=absent;j=edges_[j].next) {
            if (edges_[j].completion) clock.follow(site,Site{edges_[j].target});
        }
    }
}

void Planner::blocks(const Count count) {
    if (count>nodes_.size()+1U) throw std::invalid_argument("window blocks");
    homes_=std::max(homes_,count);
}

void Planner::want(const Site site,const Count exit,const Count demand) {
    if (exit>=homes_) throw std::invalid_argument("window exit");
    Node& node=nodes_[site.index];
    wants_.push_back(Want{exit,demand,node.wants});
    node.wants=static_cast<Count>(wants_.size()-1U);
}

void Planner::want_last() {
    for (const Name& name : names_) {
        if (name.kept && name.holds && name.value<nodes_.size())
            want(Site{name.value},homes_-1U,rows_[name.value].service.demand);
    }
    for (Count k=0U;k<nodes_.size();++k) {
        const Count demand=rows_[k].service.demand;
        const bool kept=results_[k]!=absent && names_[results_[k]].kept;
        if (demand && !kept) want(Site{k},homes_-1U,demand);
    }
}

// The dates only ever move later, so an early call for a candidate that is
// not chosen yet is harmless.
void Planner::arrive(Ready& clock,const Site site) const noexcept {
    if (!holds_) return;
    clock.release(site,barrier_);
    if (nodes_[site.index].drains) clock.release(site,clock.finish());
}

void Planner::issue(Ready& clock,const Site site) noexcept {
    arrive(clock,site);
    const Dates done=clock.issue(site);
    ledger_.issue(site,clock.launched());
    const Node& node=nodes_[site.index];
    if (node.drains || node.branches) raise(barrier_,done);
    raise(exits_[std::max(node.home,passed_)].finish,done);
    ++exits_[passed_].work;
    passed_+=static_cast<Count>(node.branches);
    for (Count j=node.wants;j!=absent;j=wants_[j].next) {
        const Want& wanted=wants_[j];
        raise(exits_[wanted.exit].delivered,Dates{done.minimum+wanted.demand,done.padded+wanted.demand});
    }
    for (Count j=node.head;j!=absent;j=edges_[j].next) {
        if (edges_[j].completion) clock.release(Site{edges_[j].target},done);
    }
}

void Planner::restart() {
    if (!started_) {
        described_.start();
        stand_in();
        want_last();
    }
    started_=true;
    ledger_=described_;
    barrier_=Dates{};
    exits_.assign(homes_,Exit{});
    passed_=0U;
}

// Closes the order just issued. An exit also waits for all earlier blocks.
Price Planner::total() {
    for (std::size_t k=1U;k<exits_.size();++k) {
        raise(exits_[k].finish,exits_[k-1U].finish);
        exits_[k].work+=exits_[k-1U].work;
    }
    return Price{exits_.back().finish,ledger_.peak(),exits_.back().work};
}

Price Planner::present() {
    restart();
    Ready clock(target_,rows_);
    follow(clock);
    for (Count k=0U;k<nodes_.size();++k) issue(clock,Site{k});
    return total();
}

Price Planner::price(const std::span<const Count> order) {
    if (order.size()!=nodes_.size()) throw std::invalid_argument("incomplete order");
    restart();
    Ready clock(target_,rows_);
    follow(clock);
    for (const Count site : order) issue(clock,Site{site});
    return total();
}

Planner::Offer Planner::offer(const Ready& clock,const Site site,const Count previous) const noexcept {
    const Node& node=nodes_[site.index];
    const bool adjacent=node.cluster!=absent && node.cluster==previous;
    const Candidate choice{site,ledger_.opens_excess(site),adjacent};
    return Offer{clock.price(choice),node.home};
}

bool Planner::preferred(const Offer& a,const Offer& b,const bool own_block_first) noexcept {
    if (own_block_first) {
        if (a.priority.launch!=b.priority.launch) return a.priority.launch<b.priority.launch;
        if (a.home!=b.home) return a.home<b.home;
    }
    return a.priority.before(b.priority);
}

// The preferred place in the ready list. One place may be left out, and is
// returned only if there is no other.
std::size_t Planner::choose(const Ready& clock,const bool own_block_first,const Count previous,
                            const std::size_t except) const noexcept {
    std::size_t take=except;
    Offer best{};
    for (std::size_t p=0U;p<ready_.size();++p) {
        if (p==except) continue;
        const Offer attempt=offer(clock,Site{ready_[p]},previous);
        if (take!=except && !preferred(attempt,best,own_block_first)) continue;
        best=attempt;
        take=p;
    }
    return take;
}

// Later starts wait for a branch. Work that fits beside it in the same tick
// goes first and does not delay it.
std::size_t Planner::fill(const Ready& clock,const bool own_block_first,const Count previous,
                          const std::size_t chosen,Tock& tock) const noexcept {
    const Tick launch=offer(clock,Site{ready_[chosen]},previous).priority.launch;
    if (launch!=tock.at) tock=Tock{launch,0U};
    ++tock.used;
    const Count width=stx_priroda::budget(target_).issue;
    if (!nodes_[ready_[chosen]].branches || tock.used>=width) return chosen;
    const std::size_t other=choose(clock,own_block_first,previous,chosen);
    const bool beside=offer(clock,Site{ready_[other]},previous).priority.launch==launch;
    return beside?other:chosen;
}

void Planner::ask(const bool own_block_first,Count& choices) {
    restart();
    Ready clock(target_,rows_);
    follow(clock);
    ready_.clear();
    route_.clear();
    for (Count k=0U;k<nodes_.size();++k) {
        Node& node=nodes_[k];
        node.waiting=node.dependencies;
        if (!node.waiting) ready_.push_back(k);
    }
    Count previous=absent;
    Tock tock{};
    while (!ready_.empty()) {
        choices+=static_cast<Count>(ready_.size()>1U);
        if (holds_) {
            for (const Count site : ready_) arrive(clock,Site{site});
        }
        std::size_t take=choose(clock,own_block_first,previous,ready_.size());
        if (homes_>1U) take=fill(clock,own_block_first,previous,take,tock);
        const Site winner{ready_[take]};
        ready_[take]=ready_.back();
        ready_.pop_back();
        route_.push_back(winner.index);
        issue(clock,winner);
        const Node& node=nodes_[winner.index];
        previous=node.cluster;
        for (Count j=node.head;j!=absent;j=edges_[j].next) {
            Node& child=nodes_[edges_[j].target];
            --child.waiting;
            if (!child.waiting) ready_.push_back(edges_[j].target);
        }
    }
    // Every edge points forward, so the graph has no cycle.
    if (route_.size()!=nodes_.size()) throw std::logic_error("incomplete proposal");
}

void Planner::sort_reads() {
    // The engine takes edges in any order, but its answer may depend on the
    // order. Give every window one. Grouped by reader, a window that is at
    // its bound is also recognized at once.
    if (!std::is_sorted(reads_.begin(),reads_.end(),ByReader{}))
        std::sort(reads_.begin(),reads_.end(),ByReader{});
}

void Planner::plan() {
    using stx_priroda::stalls::Flow;
    using stx_priroda::stalls::Graph;
    using stx_priroda::stalls::LiveOut;
    using stx_priroda::stalls::Row;
    const Count n=static_cast<Count>(nodes_.size());
    plan_rows_.clear();
    live_out_.clear();
    route_.resize(n);
    for (Count k=0U;k<n;++k) route_[k]=k;
    Tick known=0U;
    Tick stated=0U;
    Count exits=0U;
    for (Count k=0U;k<n;++k) {
        const Node& node=nodes_[k];
        const Service& service=rows_[k].service;
        const Bank bank=results_[k]==absent?Bank::none:names_[results_[k]].bank;
        const Flow flow=node.drains?Flow::drain:node.branches?Flow::gate:Flow::plain;
        plan_rows_.push_back(Row{service.lane,flow,bank,node.endless,service.minimum,service.padding});
        known+=Tick{service.minimum}+service.padding;
        if (node.endless) stated=service.padding;
        // A branch is an exit whose cost is at least its own.
        if (node.branches) live_out_.push_back(LiveOut{k,exits++,0U,false});
        for (Count j=node.wants;j!=absent;j=wants_[j].next)
            live_out_.push_back(LiveOut{k,wants_[j].exit,wants_[j].demand,false});
    }
    exits=homes_;
    // The last exit may want nothing. Its latest work stands for it.
    if (live_out_.empty() || homes_>1U) live_out_.push_back(LiveOut{n-1U,homes_-1U,0U,false});
    // Longer than the engine's clock. No order is asked for.
    if (known>=stx_priroda::stalls::horizon/2U) return;
    for (const Name& name : names_) {
        if (name.kept && name.holds) live_out_.push_back(LiveOut{name.value,stx_priroda::stalls::no_exit,0U,true});
    }
    sort_reads();
    Graph graph{};
    graph.architecture=target_;
    graph.rows=plan_rows_;
    graph.edges=reads_;
    graph.live_in=live_in_;
    graph.live_out=live_out_;
    graph.exits=exits;
    graph.long_delay=stated;
    graph.relief=homes_==1U;
    const stx_priroda::stalls::Decision decision=engine().order(graph);
    for (Count k=0U;k<decision.order.size();++k) route_[k]=decision.order[k].index;
}

// What moved between the order priced last and another, over every exit.
Movement Planner::against(const Price& before,const std::span<const Exit> exits,const Price& after) const {
    const Budget limits=stx_priroda::budget(target_);
    Movement whole=compare(before,after,limits,bounded_);
    for (std::size_t k=0U;k<exits.size();++k) {
        const Exit& old=exits[k];
        const Exit& now=exits_[k];
        merge(whole,compare(Price{old.finish,before.peak,old.work},Price{now.finish,after.peak,now.work},
                            limits,bounded_));
        merge(whole,compare(Price{old.delivered,before.peak,old.work},Price{now.delivered,after.peak,now.work},
                            limits,bounded_));
    }
    return whole;
}

// The same two orders by the rules. No exit may pay for one that improved.
Verdict Planner::weigh(const Price& before,const std::span<const Exit> exits,const Price& after) const {
    const Budget limits=stx_priroda::budget(target_);
    const bool relief=homes_==1U;
    Verdict whole=judge(before,after,limits,bounded_,relief);
    for (std::size_t k=0U;k<exits.size();++k) {
        const Exit& old=exits[k];
        const Exit& now=exits_[k];
        whole=both(whole,judge(Price{old.finish,before.peak,old.work},Price{now.finish,after.peak,now.work},
                               limits,bounded_,relief));
        whole=both(whole,judge(Price{old.delivered,before.peak,old.work},
                               Price{now.delivered,after.peak,now.work},limits,bounded_,relief));
    }
    return whole;
}

Decision Planner::settle() {
    Decision result{};
    result.bounded=bounded_;
    result.before=present();
    before_=exits_;
    Price best=result.before;
    best_exits_=before_;
    // Each attempt must beat the best so far, so a later one never trades
    // one cost for another. The order is priced afresh, whoever made it.
    bool tried=false;
    for (const Attempt attempt : {Attempt::plan,Attempt::own_block_first,Attempt::any_block}) {
        const bool planning=source_==Source::planner;
        const bool several=homes_>1U;
        if (attempt==Attempt::plan && !planning) continue;
        if (attempt==Attempt::own_block_first && !several) continue;
        // The engine cannot be told that work must stay above a branch
        // without making the branch wait for it. Where that matters its
        // plan competes with the picker's, which can be told.
        if (attempt==Attempt::any_block && planning && !several) continue;
        if (attempt==Attempt::plan) plan();
        else ask(attempt==Attempt::own_block_first,result.choices);
        const Price offered=price(route_);
        const Verdict verdict=weigh(best,best_exits_,offered);
        if (!tried) {
            result.proposed=offered;
            result.movement=against(best,best_exits_,offered);
            for (Count k=0U;k<route_.size();++k) result.same_order=result.same_order && route_[k]==k;
            result.verdict=verdict;
        }
        tried=true;
        if (verdict!=Verdict::improved) continue;
        result.by_picker=attempt!=Attempt::plan;
        best=offered;
        best_=route_;
        best_exits_=exits_;
        result.verdict=Verdict::improved;
    }
    if (result.verdict==Verdict::improved) {
        result.proposed=best;
        result.same_order=false;
        exits_=best_exits_;
        result.movement=against(result.before,before_,best);
        route_=best_;
        return result;
    }
    for (Count k=0U;k<route_.size();++k) route_[k]=k;
    return result;
}
} // namespace stx_gate
