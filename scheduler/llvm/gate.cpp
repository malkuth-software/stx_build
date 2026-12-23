#include "gate.hpp"
#include "study.hpp"
#include <algorithm>
#include <cstdlib>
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
    const Tick lower=price.finish.minimum+price.evictions*eviction.minimum;
    const Tick upper=price.finish.padded+price.evictions*eviction.padded;
    const Bound time=bounded?Bound::within(lower,upper-lower):Bound::at_least(lower);
    return Claim{time,price.peak,upper};
}

// One exit as a price. Where an evicted value is saved is not known, so
// every exit is charged for all of them.
[[nodiscard]] Price at(const Exit& exit,const Dates& finish,const Price& whole) noexcept {
    return Price{finish,whole.peak,exit.work,whole.evictions,whole.returns};
}

enum class Attempt : std::uint8_t { plan, plan_in_time, own_block_first, any_block };

// One instruction to a tick: stx_priroda::on_line. Only these budgets
// price work, evictions and returns. The published ones are left as they
// were.
using stx_priroda::on_line;

// The part of a peak that has registers.
[[nodiscard]] Pressure within(const Pressure& peak,const Budget& limits) noexcept {
    return Pressure{std::min(peak.integer,limits.integer_values),
                    std::min(peak.vector,limits.vector_values),peak.unresolved};
}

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
    result.evictions_rose=after.evictions>before.evictions;
    result.evictions_fell=after.evictions<before.evictions;
    return result;
}

Verdict judge(const Price& before,const Price& after,const Budget& limits,const bool bounded,
              const bool relief) {
    Claim old=claim(before,bounded);
    Claim now=claim(after,bounded);
    const bool later=now.time.lower()>old.time.lower() || now.stretch>old.stretch;
    if (after.work>before.work && !study().raise) return Verdict::rejected;
    const bool priced=on_line(limits);
    if (priced) {
        old.peak=within(old.peak,limits);
        now.peak=within(now.peak,limits);
    }
    if ((later && (priced || !relief)) || stx_priroda::worsens(old,now,limits)) return Verdict::rejected;
    if (stx_priroda::improves(old,now,limits) || after.work<before.work) return Verdict::improved;
    // Only between orders that are otherwise equal does a return count. A
    // peak that rose within the budget is no loss, but it is a difference.
    // Without this two orders could each improve on the other.
    const bool level=after.peak.integer<=before.peak.integer && after.peak.vector<=before.peak.vector;
    const bool nearer=priced && level && after.returns<before.returns;
    return nearer?Verdict::improved:Verdict::equal;
}

Tick evicted_by_call(const Architecture machine,const Pressure& across) noexcept {
    // The registers every callee preserves on each system of the platform.
    // On Arm64 that is x19 to x28 and the low half of v8 to v15. On x86-64
    // only the ones Linux and macOS preserve can be counted on.
    if (machine==Architecture::arm64_line) return excess(across.integer,10U)+excess(across.vector,8U);
    if (machine==Architecture::x86_64_line) return excess(across.integer,5U)+Tick{across.vector};
    return 0U;
}

void append(Price& total,const Price& next) noexcept {
    accumulate(total.finish,next.finish);
    total.peak.integer=std::max(total.peak.integer,next.peak.integer);
    total.peak.vector=std::max(total.peak.vector,next.peak.vector);
    total.peak.unresolved=std::max(total.peak.unresolved,next.peak.unresolved);
    total.work+=next.work;
    total.evictions+=next.evictions;
    total.returns+=next.returns;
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
    whole.evictions_rose=whole.evictions_rose || part.evictions_rose;
    whole.evictions_fell=whole.evictions_fell || part.evictions_fell;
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
    rejected_evictions+=static_cast<Tick>(lost && moved.evictions_rose);
    gathered+=static_cast<Tick>(won && decision.gathered);
    evictions_before+=decision.before.evictions;
    evictions_committed+=won?decision.proposed.evictions:decision.before.evictions;
    returns_before+=decision.before.returns;
    returns_committed+=won?decision.proposed.returns:decision.before.returns;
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
    links+=decision.links;
    apart_before+=decision.apart_before;
    apart_kept+=decision.apart_kept;
    if (!won || (!moved.lower_rose && !moved.upper_rose)) return;
    ++restored;
    accumulate(restored_cost,Dates{std::max(next.minimum,old.minimum)-old.minimum,
                                   std::max(next.padded,old.padded)-old.padded});
}

void refuse_by_throwing(const char* reason) {
    throw IllegalRoute(reason);
}

void Planner::check(const std::span<const Count> order) {
    const std::size_t n=nodes_.size();
    const char* broken=nullptr;
    if (order.size()!=n) broken="route has the wrong length";
    places_.assign(n,absent);
    for (std::size_t k=0U;k<order.size() && !broken;++k) {
        const Count site=order[k];
        if (site>=n || places_[site]!=absent) broken="route is not a permutation of the window";
        else places_[site]=static_cast<Count>(k);
    }
    for (std::size_t from=0U;from<n && !broken;++from) {
        for (Count j=nodes_[from].head;j!=absent && !broken;j=edges_[j].next) {
            if (places_[from]>=places_[edges_[j].target]) broken="route breaks a dependence";
        }
    }
    if (!broken) return;
    refusal_(broken);
    std::abort();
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
    operands_=operands;
    through_=Pressure{};
    touched_.clear();
    links_.clear();
    prefer_.clear();
    offers_.clear();
    bunching_=source_==Source::slide && !study().no_bunch;
    described_.reset(target,sites,operands);
    holds_=false;
    homes_=1U;
    bounded_=true;
    started_=false;
}

void Planner::line(const Site site,const Count number) {
    if (number>=nodes_.size()) throw std::invalid_argument("window line");
    nodes_[site.index].line=number;
    if (number>=touched_.size()) touched_.resize(number+1U,0U);
}

bool Planner::link(const Site first,const Site second,const bool merges) {
    const std::size_t n=nodes_.size();
    if (first.index>=n || second.index>=n || first.index==second.index) return false;
    Node& lead=nodes_[first.index];
    Node& next=nodes_[second.index];
    if (lead.next!=absent || next.follows!=absent) return false;
    lead.next=second.index;
    next.follows=first.index;
    next.joins=merges;
    links_.push_back(stx_priroda::stalls::Link{first,second});
    return true;
}

Count Planner::apart(const std::span<const Count> order) {
    places_.assign(nodes_.size(),absent);
    for (std::size_t k=0U;k<order.size();++k) places_[order[k]]=static_cast<Count>(k);
    Count result=0U;
    for (const stx_priroda::stalls::Link& link : links_)
        result+=static_cast<Count>(places_[link.second.index]!=places_[link.first.index]+1U);
    return result;
}

Count Planner::apart_incoming() const noexcept {
    Count result=0U;
    for (const stx_priroda::stalls::Link& link : links_)
        result+=static_cast<Count>(link.second.index!=link.first.index+1U);
    return result;
}

bool Planner::bound(const std::size_t k) const noexcept {
    const bool pair=k+1U<trial_.size() && nodes_[trial_[k+1U]].follows==trial_[k];
    return pair;
}

void Planner::carried(const Pressure& through) {
    if (!names_.empty()) throw std::logic_error("values described before those carried");
    through_=through;
    described_.reset(target_,static_cast<Count>(nodes_.size()),operands_,through);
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
    const Node& node=nodes_[site.index];
    // A pair that merges is one instruction: one place, one piece of work.
    const bool joined=node.joins && node.follows==last_;
    const Dates done=joined?clock.join(site):clock.issue(site);
    last_=site.index;
    ledger_.issue(site,clock.launched());
    if (tracing_) {
        launch_.push_back(clock.launched().minimum);
        live_.push_back(ledger_.live());
    }
    if (node.drains || node.branches) raise(barrier_,done);
    if (node.drains) {
        // The call's own result arrives after it and is not saved by it.
        Pressure across=ledger_.live();
        const Count own=results_[site.index];
        if (own!=absent) {
            across.integer-=static_cast<Count>(names_[own].bank==Bank::integer);
            across.vector-=static_cast<Count>(names_[own].bank==Bank::vector);
        }
        evicted_+=evicted_by_call(target_,across);
    }
    if (node.line!=absent) {
        returns_+=static_cast<Tick>(line_!=node.line && touched_[node.line]);
        touched_[node.line]=1U;
        line_=node.line;
    }
    raise(exits_[std::max(node.home,passed_)].finish,done);
    exits_[passed_].work+=static_cast<Tick>(!joined);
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
    launch_.clear();
    live_.clear();
    barrier_=Dates{};
    exits_.assign(homes_,Exit{});
    passed_=0U;
    evicted_=0U;
    returns_=0U;
    line_=absent;
    last_=absent;
    std::fill(touched_.begin(),touched_.end(),static_cast<unsigned char>(0U));
}

// Closes the order just issued. An exit also waits for all earlier blocks.
Price Planner::total() {
    for (std::size_t k=1U;k<exits_.size();++k) {
        raise(exits_[k].finish,exits_[k-1U].finish);
        exits_[k].work+=exits_[k-1U].work;
    }
    const Pressure peak=ledger_.peak();
    Tick lost=evicted_;
    const Budget limits=stx_priroda::budget(target_);
    if (on_line(limits)) {
        lost+=Tick{excess(peak.integer,limits.integer_values)}+excess(peak.vector,limits.vector_values);
    }
    if (!study().evictions) lost=0U;
    return Price{exits_.back().finish,peak,exits_.back().work,lost,returns_};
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
    const bool adjacent=node.follows!=absent && node.follows==previous;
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
        // The site linked to the one just issued goes next if it is ready.
        // Otherwise the pair would be split by whatever came between.
        std::size_t take=ready_.size();
        const Count partner=previous==absent?absent:nodes_[previous].next;
        for (std::size_t p=0U;p<ready_.size() && partner!=absent;++p) {
            if (ready_[p]==partner) take=p;
        }
        if (take==ready_.size()) {
            take=choose(clock,own_block_first,previous,ready_.size());
            if (homes_>1U) take=fill(clock,own_block_first,previous,take,tock);
        }
        const Site winner{ready_[take]};
        ready_[take]=ready_.back();
        ready_.pop_back();
        route_.push_back(winner.index);
        issue(clock,winner);
        const Node& node=nodes_[winner.index];
        previous=winner.index;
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

void Planner::plan(const bool relief) {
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
    graph.links=links_;
    graph.exits=exits;
    graph.long_delay=stated;
    graph.relief=relief && homes_==1U;
    graph.through=through_;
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
        merge(whole,compare(at(old,old.finish,before),at(now,now.finish,after),limits,bounded_));
        merge(whole,compare(at(old,old.delivered,before),at(now,now.delivered,after),limits,bounded_));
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
        whole=both(whole,judge(at(old,old.finish,before),at(now,now.finish,after),limits,bounded_,relief));
        whole=both(whole,judge(at(old,old.delivered,before),at(now,now.delivered,after),limits,bounded_,relief));
    }
    return whole;
}

// Whether a site may move up over the places from..to of the trial order.
bool Planner::passes(const Count site,const std::size_t from,const std::size_t to) const noexcept {
    for (std::size_t k=from;k<to;++k) {
        const Node& node=nodes_[trial_[k]];
        if (node.branches || node.drains) return false;
        for (Count j=node.head;j!=absent;j=edges_[j].next) {
            if (edges_[j].target==site) return false;
        }
    }
    return true;
}

bool Planner::gather(Price& best) {
    constexpr std::size_t reach=16U;
    constexpr Count attempts=8U;
    if (!on_line(stx_priroda::budget(target_)) || best.returns==0U) return false;
    trial_=best_;
    bool found=false;
    Count tried=0U;
    for (std::size_t k=0U;k+2U<trial_.size() && tried<attempts;++k) {
        const Count line=nodes_[trial_[k]].line;
        if (line==absent) continue;
        std::size_t next=k+1U;
        const std::size_t end=std::min(trial_.size(),k+1U+reach);
        bool left=false;
        while (next<end && nodes_[trial_[next]].line!=line) {
            left=left || nodes_[trial_[next]].line!=absent;
            ++next;
        }
        // Nothing to gain unless another line comes in between. A linked
        // pair is never split, neither where the access lands nor where it
        // leaves.
        if (next>=end || !left || !passes(trial_[next],k+1U,next)) continue;
        if (bound(k) || bound(next-1U) || bound(next)) continue;
        const std::vector<Count>::iterator first=trial_.begin()+static_cast<std::ptrdiff_t>(k+1U);
        const std::vector<Count>::iterator last=trial_.begin()+static_cast<std::ptrdiff_t>(next);
        std::rotate(first,last,last+1);
        ++tried;
        const Price offered=price(trial_);
        if (weigh(best,best_exits_,offered)!=Verdict::improved) {
            std::rotate(first,first+1,last+1);
            continue;
        }
        best=offered;
        best_=trial_;
        best_exits_=exits_;
        found=true;
    }
    return found;
}

void Planner::weak(const Site before,const Site after) {
    const std::size_t n=nodes_.size();
    if (before.index>=n || after.index>=n || before.index==after.index) return;
    prefer_.push_back(Prefer{before.index,after.index});
}

void Planner::end(const Site site,const bool top) {
    if (site.index>=nodes_.size()) throw std::invalid_argument("window end");
    nodes_[site.index].end=top?1U:2U;
}

// The slide's own price: the finish on the line, where every instruction
// takes a tick except the second of a pair that merges, plus one move for
// each preference of LLVM's copy constraint the order breaks, plus a save
// and a reload for each value the budget or a call puts out of its
// register.
Planner::Score Planner::score(const std::span<const Count> order) {
    const Price whole=price(order);
    const Budget limits=stx_priroda::budget(target_);
    position_.resize(order.size());
    for (std::size_t k=0U;k<order.size();++k) position_[order[k]]=static_cast<Count>(k);
    Tick moves=0U;
    for (const Prefer& prefer : prefer_) moves+=static_cast<Tick>(position_[prefer.before]>position_[prefer.after]);
    const Tick out=evicted_+excess(whole.peak.integer,limits.integer_values)+excess(whole.peak.vector,limits.vector_values);
    return Score{whole.finish.minimum+moves+2U*out,whole.finish.padded};
}

// The pressure along the line last priced while tracing: live values and
// those beyond the budget at each place, the wait nothing covers before
// it, and a score that grows with all three around it.
void Planner::trace_profile(const std::span<const Count> order) {
    const std::size_t n=order.size();
    const Budget limits=stx_priroda::budget(target_);
    profile_.resize(n);
    if (launch_.size()!=n || live_.size()!=n) throw std::logic_error("slide profile");
    for (std::size_t k=0U;k<n;++k) {
        Point& point=profile_[k];
        point.live=live_[k].integer+live_[k].vector;
        point.over=excess(live_[k].integer,limits.integer_values)+excess(live_[k].vector,limits.vector_values);
        const Tick earlier=k==0U?0U:launch_[k-1U]+1U;
        point.wait=launch_[k]>earlier?launch_[k]-earlier:0U;
    }
    const Count room=std::max<Count>(1U,limits.integer_values);
    for (std::size_t k=0U;k<n;++k) {
        Tick around=profile_[k].wait;
        if (k>0U) around+=profile_[k-1U].wait;
        if (k+1U<n) around+=profile_[k+1U].wait;
        const Count crowd=static_cast<Count>((8U*live_[k].integer)/room);
        profile_[k].score=4U*profile_[k].over+static_cast<Count>(std::min<Tick>(around,Tick{1U}<<20U))+crowd;
    }
}

// The first site of the car holding site, or the site itself when nothing
// is bunched. A car is a chain of links the buncher made, kept whole.
Count Planner::head(const Count site) const noexcept {
    if (!bunching_) return site;
    Count at=site;
    while (nodes_[at].follows!=absent) at=nodes_[at].follows;
    return at;
}

Count Planner::length(const Count first) const noexcept {
    Count count=1U;
    if (!bunching_) return count;
    for (Count at=nodes_[first].next;at!=absent;at=nodes_[at].next) ++count;
    return count;
}

void Planner::offer(const Site first,const Site second,const Car kind,const bool vanishes) {
    const std::size_t n=nodes_.size();
    if (first.index>=n || second.index>=n || first.index==second.index) return;
    offers_.push_back(Bind{first.index,second.index,kind,vanishes});
}

// Whether binding the car ending in last to the car starting with first
// leaves the graph of cars without a cycle, so nothing outside has to sit
// between their members. Kahn's walk over cars, with that one join made.
bool Planner::contractible(const Count last,const Count first) {
    const std::size_t n=nodes_.size();
    const Count joined=head(last);
    const Count other=first;
    pending_.assign(n,0U);
    for (std::size_t x=0U;x<n;++x) {
        Count from=head(static_cast<Count>(x));
        if (from==other) from=joined;
        for (Count j=nodes_[x].head;j!=absent;j=edges_[j].next) {
            Count to=head(edges_[j].target);
            if (to==other) to=joined;
            if (from!=to) ++pending_[to];
        }
    }
    stack_.clear();
    Count cars=0U;
    for (std::size_t x=0U;x<n;++x) {
        const Count unit=static_cast<Count>(x);
        if (head(unit)!=unit || unit==other) continue;
        ++cars;
        if (!pending_[unit]) stack_.push_back(unit);
    }
    Count seen=0U;
    while (!stack_.empty()) {
        const Count unit=stack_.back();
        stack_.pop_back();
        ++seen;
        for (std::size_t round=0U;round<2U;++round) {
            Count member=round==0U?unit:(unit==joined?other:absent);
            for (;member!=absent;member=nodes_[member].next) {
                for (Count j=nodes_[member].head;j!=absent;j=edges_[j].next) {
                    Count to=head(edges_[j].target);
                    if (to==other) to=joined;
                    if (to==unit) continue;
                    if (--pending_[to]==0U) stack_.push_back(to);
                }
                if (!bunching_) break;
            }
        }
    }
    return seen==cars;
}

// The eager buncher (owner, 2026-12-23): a forward pass that binds pairs
// into cars, which everything downstream moves as one and never splits.
// Kinds are taken in order of value, each forward through the window. A
// car has at most four members; a bind is refused if a site is already
// bound on that side, if the car would grow past four, if an edge inside
// would run backwards along it, or if a third instruction would have to
// sit between its members.
void Planner::bunch() {
    constexpr Count largest=4U;
    bunch_report_=BunchReport{};
    for (const Bind& bind : offers_) ++bunch_report_.offered[static_cast<std::size_t>(bind.kind)];
    for (std::size_t kind=0U;kind<4U;++kind) {
        for (const Bind& bind : offers_) {
            if (static_cast<std::size_t>(bind.kind)!=kind) continue;
            Node& lead=nodes_[bind.first];
            Node& next=nodes_[bind.second];
            if (lead.next!=absent || next.follows!=absent || head(bind.first)==head(bind.second)) {
                ++bunch_report_.refused_taken[kind];
                continue;
            }
            if (length(head(bind.first))+length(bind.second)>largest) {
                ++bunch_report_.refused_size[kind];
                continue;
            }
            // Members in chain order: no edge may run from a later one back.
            bool backwards=false;
            for (Count a=bind.second;a!=absent && !backwards;a=nodes_[a].next) {
                for (Count b=head(bind.first);b!=absent && !backwards;b=nodes_[b].next) {
                    backwards=depends(a,b);
                    if (b==bind.first) break;
                }
            }
            if (backwards) {
                ++bunch_report_.refused_order[kind];
                continue;
            }
            if (!contractible(bind.first,bind.second)) {
                ++bunch_report_.refused_cycle[kind];
                continue;
            }
            lead.next=bind.second;
            next.follows=bind.first;
            next.joins=bind.vanishes;
            if (kind==static_cast<std::size_t>(Car::copy)) {
                lead.end=0U;
                next.end=0U;
                bunch_report_.vanishing+=static_cast<Count>(bind.vanishes);
            }
            ++bunch_report_.bound[kind];
        }
    }
    for (std::size_t x=0U;x<nodes_.size();++x) {
        const Count unit=static_cast<Count>(x);
        if (head(unit)!=unit || nodes_[unit].next==absent) continue;
        ++bunch_report_.cars;
        bunch_report_.members+=length(unit);
    }
}

bool Planner::depends(const Count from,const Count to) const noexcept {
    for (Count j=nodes_[from].head;j!=absent;j=edges_[j].next) {
        if (edges_[j].target==to) return true;
    }
    return false;
}

bool Planner::unit_depends(const Count from,const Count to) const noexcept {
    for (Count a=from;a!=absent;a=bunching_?nodes_[a].next:absent) {
        for (Count b=to;b!=absent;b=bunching_?nodes_[b].next:absent) {
            if (depends(a,b)) return true;
        }
    }
    return false;
}

bool Planner::fixed(const Count unit) const noexcept {
    for (Count a=unit;a!=absent;a=bunching_?nodes_[a].next:absent) {
        const Node& node=nodes_[a];
        if (node.end || node.drains || node.branches) return true;
    }
    return false;
}

// Whether the units at..at+group-1 may pass shift units, earlier when
// negative. Nothing passed may depend on them, or they on it, and neither
// side may hold a call, a branch or a copy held at an end.
bool Planner::movable(const std::span<const Count> units,const std::size_t at,const std::size_t group,
                      const std::ptrdiff_t shift) const noexcept {
    const std::size_t n=units.size();
    std::size_t from=0U;
    std::size_t to=0U;
    if (shift<0) {
        const std::size_t back=static_cast<std::size_t>(-shift);
        if (at<back) return false;
        from=at-back;
        to=at;
    } else {
        if (at+group+static_cast<std::size_t>(shift)>n) return false;
        from=at+group;
        to=at+group+static_cast<std::size_t>(shift);
    }
    for (std::size_t k=at;k<at+group;++k) {
        if (fixed(units[k])) return false;
    }
    for (std::size_t p=from;p<to;++p) {
        if (fixed(units[p])) return false;
        for (std::size_t k=at;k<at+group;++k) {
            if (shift<0 && unit_depends(units[p],units[k])) return false;
            if (shift>0 && unit_depends(units[k],units[p])) return false;
        }
    }
    return true;
}

void Planner::expand(const std::span<const Count> units,std::vector<Count>& order) const {
    order.clear();
    for (const Count unit : units) {
        for (Count a=unit;a!=absent;a=bunching_?nodes_[a].next:absent) order.push_back(a);
    }
}

void Planner::backwards() {
    const std::size_t n=nodes_.size();
    pending_.assign(n,0U);
    pred_start_.assign(n+1U,0U);
    for (std::size_t x=0U;x<n;++x) {
        const Count from=head(static_cast<Count>(x));
        for (Count j=nodes_[x].head;j!=absent;j=edges_[j].next) {
            if (head(edges_[j].target)!=from) ++pending_[from];
            ++pred_start_[edges_[j].target+1U];
        }
    }
    for (std::size_t k=0U;k<n;++k) pred_start_[k+1U]+=pred_start_[k];
    pred_list_.resize(pred_start_[n]);
    fresh_.assign(pred_start_.begin(),pred_start_.end()-1);
    for (std::size_t x=0U;x<n;++x) {
        for (Count j=nodes_[x].head;j!=absent;j=edges_[j].next) {
            pred_list_[fresh_[edges_[j].target]]=static_cast<Count>(x);
            ++fresh_[edges_[j].target];
        }
    }
    placed_.assign(n,0U);
    stack_.clear();
    top_.clear();
    bottom_.clear();
    for (std::size_t k=0U;k<n;++k) {
        const Count unit=static_cast<Count>(k);
        if (head(unit)!=unit || pending_[unit]) continue;
        if (nodes_[unit].end==1U) top_.push_back(unit);
        else if (nodes_[unit].end==2U) bottom_.push_back(unit);
        else stack_.push_back(unit);
    }
    route_.resize(n);
    std::size_t slot=n;
    Count want=absent;
    while (slot!=0U) {
        Count pick=absent;
        if (!bunching_ && want!=absent && !placed_[want] && !pending_[want] && !nodes_[want].end) pick=want;
        if (pick==absent) {
            for (const Count k : bottom_) {
                if (!placed_[k] && (pick==absent || k>pick)) pick=k;
            }
        }
        while (pick==absent && !stack_.empty()) {
            const Count k=stack_.back();
            stack_.pop_back();
            if (!placed_[k]) pick=k;
        }
        if (pick==absent) {
            for (const Count k : top_) {
                if (!placed_[k] && (pick==absent || k>pick)) pick=k;
            }
        }
        if (pick==absent) throw std::logic_error("window edges form a cycle");
        // The unit goes in whole, its members in chain order.
        const Count count=length(pick);
        if (slot<count) throw std::logic_error("slide placement overran");
        slot-=count;
        std::size_t at=slot;
        for (Count a=pick;a!=absent;a=bunching_?nodes_[a].next:absent) {
            placed_[a]=1U;
            route_[at]=a;
            ++at;
        }
        want=nodes_[pick].follows;
        fresh_.clear();
        for (Count a=pick;a!=absent;a=bunching_?nodes_[a].next:absent) {
            for (Count j=pred_start_[a];j<pred_start_[a+1U];++j) {
                const Count x=head(pred_list_[j]);
                if (x==pick) continue;
                --pending_[x];
                if (!pending_[x]) fresh_.push_back(x);
            }
        }
        std::sort(fresh_.begin(),fresh_.end());
        for (const Count x : fresh_) {
            if (nodes_[x].end==1U) top_.push_back(x);
            else if (nodes_[x].end==2U) bottom_.push_back(x);
            else stack_.push_back(x);
        }
    }
}

// The owner's slide (DESIGN.md, 2026-12-23): from the backwards placement,
// move one unit (an instruction or a car), or two or three side by side,
// to a neighbouring place, and keep the move only if the price falls.
// Effort follows the pressure: a fixed budget of attempts, four per
// instruction, spent at the place with the highest score, wider there, and
// nowhere the line is flat. After each kept move the profile is taken
// again, so effort goes to where the peak now is. The study slide-even
// spends the same budget evenly. Moves are tried in a fixed order and
// exact ties keep the current order.
void Planner::slide() {
    constexpr Count per_instruction=4U;
    constexpr Count flat=2U;
    constexpr Count hot=4U;
    const std::size_t n=nodes_.size();
    report_=SlideReport{};
    report_.even=study().slide_even;
    if (bunching_) bunch();
    backwards();
    check(route_);
    units_.clear();
    for (const Count site : route_) {
        if (head(site)==site) units_.push_back(site);
    }
    profile_.assign(n,Point{});
    tracing_=true;
    Score current=score(route_);
    trace_profile(route_);
    tracing_=false;
    report_.start=current.main;
    report_.finish=current.main;
    if (units_.size()<2U) return;
    Count left=per_instruction*static_cast<Count>(n);
    report_.budget=left;
    tried_.assign(n,0U);
    unit_at_.resize(n);
    std::size_t cursor=0U;
    bool kept_in_pass=false;
    while (left) {
        // Which unit each place holds.
        std::size_t place=0U;
        for (std::size_t u=0U;u<units_.size();++u) {
            for (Count a=units_[u];a!=absent;a=bunching_?nodes_[a].next:absent) {
                unit_at_[place]=static_cast<Count>(u);
                ++place;
            }
        }
        std::size_t center=n;
        if (report_.even) {
            if (cursor==n) {
                if (!kept_in_pass) break;
                cursor=0U;
                kept_in_pass=false;
            }
            center=cursor;
            ++cursor;
        } else {
            for (std::size_t k=0U;k<n;++k) {
                if (tried_[k] || profile_[k].score<flat) continue;
                if (center==n || profile_[k].score>profile_[center].score) center=k;
            }
            if (center==n) break;
            tried_[center]=1U;
        }
        const Count heat=profile_[center].score;
        const std::size_t width=report_.even?1U:1U+std::min<std::size_t>(3U,heat/4U);
        const std::size_t unit=unit_at_[center];
        bool kept=false;
        for (std::size_t group=1U;group<=3U && !kept && left;++group) {
            if (unit+group>units_.size()) break;
            for (std::size_t step=1U;step<=width && !kept && left;++step) {
                for (int side=0;side<2 && !kept && left;++side) {
                    const std::ptrdiff_t shift=side==0?-static_cast<std::ptrdiff_t>(step):static_cast<std::ptrdiff_t>(step);
                    --left;
                    ++report_.attempts;
                    ++profile_[center].tries;
                    if (heat>=hot) ++report_.hot;
                    else ++report_.cold;
                    if (!movable(units_,unit,group,shift)) continue;
                    trial_units_=units_;
                    if (shift<0) {
                        const std::size_t back=static_cast<std::size_t>(-shift);
                        std::rotate(trial_units_.begin()+static_cast<std::ptrdiff_t>(unit-back),
                                    trial_units_.begin()+static_cast<std::ptrdiff_t>(unit),
                                    trial_units_.begin()+static_cast<std::ptrdiff_t>(unit+group));
                    } else {
                        std::rotate(trial_units_.begin()+static_cast<std::ptrdiff_t>(unit),
                                    trial_units_.begin()+static_cast<std::ptrdiff_t>(unit+group),
                                    trial_units_.begin()+static_cast<std::ptrdiff_t>(unit+group)+shift);
                    }
                    expand(trial_units_,trial_);
                    tracing_=true;
                    const Score offered=score(trial_);
                    tracing_=false;
                    if (!lower(offered,current)) continue;
                    units_=trial_units_;
                    route_=trial_;
                    current=offered;
                    trace_profile(route_);
                    ++report_.accepted;
                    kept=true;
                    kept_in_pass=true;
                    const std::size_t near=4U*(step+group)+4U;
                    const std::size_t first=center>near?center-near:0U;
                    const std::size_t last=std::min(n,center+near);
                    for (std::size_t k=first;k<last;++k) tried_[k]=0U;
                }
            }
        }
    }
    report_.finish=current.main;
}

Decision Planner::settle() {
    Decision result{};
    result.bounded=bounded_;
    result.links=static_cast<Count>(links_.size());
    result.before=present();
    before_=exits_;
    Price best=result.before;
    best_exits_=before_;
    best_.resize(nodes_.size());
    for (Count k=0U;k<best_.size();++k) best_[k]=k;
    // Each attempt must beat the best so far, so a later one never trades
    // one cost for another. The order is priced afresh, whoever made it.
    bool tried=false;
    if (source_==Source::slide) {
        slide();
        const Price offered=price(route_);
        const Verdict verdict=weigh(best,best_exits_,offered);
        result.proposed=offered;
        result.movement=against(best,best_exits_,offered);
        for (Count k=0U;k<route_.size();++k) result.same_order=result.same_order && route_[k]==k;
        result.verdict=verdict;
        tried=true;
        if (verdict==Verdict::improved) {
            best=offered;
            best_=route_;
            best_exits_=exits_;
        }
    }
    for (const Attempt attempt : {Attempt::plan,Attempt::plan_in_time,Attempt::own_block_first,
                                  Attempt::any_block}) {
        if (source_==Source::slide) break;
        const bool planning=source_==Source::planner;
        const bool several=homes_>1U;
        if (attempt==Attempt::plan && !planning) continue;
        // The engine gives up time for registers without limit. If that
        // price was too high, ask for the best order that is no later.
        if (attempt==Attempt::plan_in_time &&
            (!planning || several || !on_line(stx_priroda::budget(target_)) || result.verdict==Verdict::improved ||
             stx_priroda::fits(result.before.peak,stx_priroda::budget(target_)))) continue;
        if (attempt==Attempt::own_block_first && !several) continue;
        // The engine cannot be told that work must stay above a branch
        // without making the branch wait for it. Where that matters its
        // plan competes with the picker's, which can be told.
        if (attempt==Attempt::any_block && planning && !several) continue;
        const bool asked=attempt==Attempt::plan || attempt==Attempt::plan_in_time;
        if (asked) plan(attempt==Attempt::plan);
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
        result.by_picker=!asked;
        best=offered;
        best_=route_;
        best_exits_=exits_;
        result.verdict=Verdict::improved;
    }
    if (gather(best)) {
        result.verdict=Verdict::improved;
        result.gathered=true;
    }
    if (result.verdict==Verdict::improved) {
        result.proposed=best;
        result.same_order=false;
        exits_=best_exits_;
        result.movement=against(result.before,before_,best);
        route_=best_;
        check(route_);
        result.apart_before=apart_incoming();
        result.apart_kept=apart(route_);
        return result;
    }
    for (Count k=0U;k<route_.size();++k) route_[k]=k;
    result.apart_before=apart_incoming();
    result.apart_kept=result.apart_before;
    return result;
}
} // namespace stx_gate
