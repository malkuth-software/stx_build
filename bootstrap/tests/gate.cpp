// The gate alone, over graphs drawn at random. Each property holds for
// every window, so a defect in one shape shows up without a test for it.
#include "gate.hpp"
#include "study.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace stx_gate;
using stx_priroda::Bank;
using stx_priroda::dispatch::Lane;
using stx_priroda::dispatch::Version;

void check(const bool passed,const char* name) {
    if (!passed) throw std::logic_error(name);
}

// The budget under test: the published one or the line.
Architecture machine{Architecture::arm64};

struct Random {
    std::uint64_t state{};
    [[nodiscard]] Count below(const Count limit) noexcept {
        state=state*6364136223846793005ULL+1442695040888963407ULL;
        const Count value=static_cast<Count>((state>>33U)%limit);
        return value;
    }
};

struct Arc {
    Site from{};
    Site to{};
    bool completion{};
};

struct Graph {
    std::vector<Service> services{};
    std::vector<Arc> arcs{};
    std::vector<bool> calls{};
    std::vector<bool> exported{};
    std::vector<bool> branches{};
    std::vector<Count> homes{};
    std::vector<Count> lines{};
    Pressure through{};
    Count blocks{1U};
    bool bounded{true};
};

[[nodiscard]] Graph draw(Random& random,const Count n,const bool calls) {
    Graph graph{};
    const Count density=1U+random.below(9U);
    for (Count k=0U;k<n;++k) {
        const Count shape=random.below(10U);
        Service service{};
        if (shape<3U) service=Service{Lane::memory,4U,1U,random.below(3U)};
        else if (shape==3U) service=Service{Lane::product,random.below(2U)?3U:12U,0U,0U};
        else if (shape==4U) service=Service{Lane::memory,1U,0U,0U};
        const bool call=calls && random.below(6U)==0U;
        if (call) service=Service{Lane::ordinary,1U+random.below(200U),0U,random.below(9U)};
        graph.services.push_back(service);
        graph.calls.push_back(call);
        graph.exported.push_back(random.below(3U)==0U);
        for (Count from=0U;from<k;++from) {
            if (random.below(10U+k)<density) graph.arcs.push_back(Arc{Site{from},Site{k},random.below(5U)!=0U});
        }
    }
    graph.bounded=random.below(5U)!=0U;
    for (Count k=0U;k<n;++k)
        graph.lines.push_back(graph.services[k].lane==Lane::memory && random.below(4U)?random.below(std::min(4U,n)):absent);
    // Half the time enough passes through to leave little room.
    if (random.below(2U)) graph.through=Pressure{random.below(30U),random.below(34U),0U};
    graph.branches.assign(n,false);
    graph.homes.assign(n,0U);
    if (calls || random.below(2U)) return graph;
    // Cut the window into blocks. Each but the last ends in a branch, and
    // each site may rise as far as a proof drawn here allows.
    std::vector<Count> ends{};
    for (Count k=0U;k<n;++k) {
        graph.homes[k]=static_cast<Count>(ends.size());
        if (k+1U==n || random.below(7U)) {
            const Count top=ends.empty()?0U:random.below(graph.homes[k]+1U);
            if (top) graph.arcs.push_back(Arc{Site{ends[top-1U]},Site{k},true});
            continue;
        }
        graph.branches[k]=true;
        graph.services[k]=Service{};
        const Count first=ends.empty()?0U:ends.back();
        // Some work may sink below the branch.
        for (Count j=first;j<k;++j) if (random.below(3U)) graph.arcs.push_back(Arc{Site{j},Site{k},j==first && !ends.empty()});
        ends.push_back(k);
    }
    graph.blocks=static_cast<Count>(ends.size())+1U;
    return graph;
}

// Edges are given in the stated order. The answer may not depend on it.
void describe(Planner& planner,const Graph& graph,const std::span<const Arc> arcs) {
    const Count n=static_cast<Count>(graph.services.size());
    planner.begin(machine,n,static_cast<Count>(arcs.size())+2U*n);
    planner.carried(graph.through);
    std::vector<Version> values{};
    for (Count k=0U;k<n;++k) {
        planner.service(Site{k})=graph.services[k];
        if (graph.calls[k]) planner.drain(Site{k});
        if (graph.branches[k]) planner.branch(Site{k});
        planner.home(Site{k},graph.homes[k]);
        if (graph.lines[k]!=absent) planner.line(Site{k},graph.lines[k]);
        values.push_back(planner.define(Site{k},k%5U==0U?Bank::vector:Bank::integer));
    }
    for (Count k=0U;k<n;++k) {
        for (const Arc& arc : graph.arcs) {
            if (arc.to.index==k && arc.completion) planner.read(Site{k},values[arc.from.index]);
        }
        if (graph.exported[k]) planner.retain(values[k]);
    }
    for (const Arc& arc : arcs) check(planner.require(arc.from,arc.to,arc.completion),"refused edge");
    if (!graph.bounded) planner.unbounded(Site{0U});
}

[[nodiscard]] bool same(const Price& a,const Price& b) {
    const bool equal=a.finish.minimum==b.finish.minimum && a.finish.padded==b.finish.padded &&
                     a.peak.integer==b.peak.integer && a.peak.vector==b.peak.vector &&
                     a.peak.unresolved==b.peak.unresolved && a.work==b.work &&
                     a.evictions==b.evictions && a.returns==b.returns;
    return equal;
}

[[nodiscard]] Count over(const Count live,const Count limit) {
    const Count excess=live>limit?live-limit:0U;
    return excess;
}

// The clock written out again from its definition: starts never go back,
// each tick has so many slots, a branch holds what follows it, and a call
// waits for everything and holds everything. Returns the cost at each exit.
struct Ticks {
    std::vector<Tick> exits{};
    // Instructions run up to each exit, and returns to a line.
    std::vector<Tick> work{};
    Tick returns{};
    // The latest wanted result with the work that still needs it.
    Tick delivered{};
};
[[nodiscard]] Ticks replay(const Graph& graph,const std::span<const Count> order,const bool padded) {
    const Budget limits=stx_priroda::budget(machine);
    std::vector<Tick> done(order.size(),0U);
    Ticks result{};
    result.exits.assign(graph.blocks,0U);
    result.work.assign(graph.blocks,0U);
    Count passed=0U;
    Count line=absent;
    std::array<bool,4> touched{};
    Tick now=0U;
    Tick held=0U;
    Tick last=0U;
    Count issued=0U;
    Count memory=0U;
    Count products=0U;
    for (const Count k : order) {
        const Service& service=graph.services[k];
        Tick start=std::max(now,held);
        if (graph.calls[k]) start=std::max(start,last);
        for (const Arc& arc : graph.arcs) {
            if (arc.to.index==k && arc.completion) start=std::max(start,done[arc.from.index]);
        }
        const bool full=issued==limits.issue || (service.lane==Lane::memory && memory==limits.memory) ||
                        (service.lane==Lane::product && products==1U);
        if (start==now && full) ++start;
        if (start!=now) {
            issued=0U;
            memory=0U;
            products=0U;
        }
        now=start;
        ++issued;
        memory+=static_cast<Count>(service.lane==Lane::memory);
        products+=static_cast<Count>(service.lane==Lane::product);
        done[k]=start+service.minimum+(padded?service.padding:0U);
        last=std::max(last,done[k]);
        if (graph.calls[k] || graph.branches[k]) held=std::max(held,done[k]);
        for (Count exit=std::max(graph.homes[k],passed);exit<graph.blocks;++exit)
            result.exits[exit]=std::max(result.exits[exit],done[k]);
        for (Count exit=passed;exit<graph.blocks;++exit) ++result.work[exit];
        if (graph.lines[k]!=absent) {
            result.returns+=static_cast<Tick>(line!=graph.lines[k] && touched[graph.lines[k]]);
            touched[graph.lines[k]]=true;
            line=graph.lines[k];
        }
        passed+=static_cast<Count>(graph.branches[k]);
        if (graph.exported[k] || service.demand) result.delivered=std::max(result.delivered,done[k]+service.demand);
    }
    return result;
}

void clocks(const Graph& graph,const std::span<const Count> order,const std::span<const Exit> exits) {
    const std::vector<Tick> lower=replay(graph,order,false).exits;
    const std::vector<Tick> work=replay(graph,order,false).work;
    const std::vector<Tick> upper=replay(graph,order,true).exits;
    check(exits.size()==lower.size(),"exit count");
    for (std::size_t k=0U;k<exits.size();++k)
        check(exits[k].finish.minimum==lower[k] && exits[k].finish.padded==upper[k] && exits[k].work==work[k],
              "clock differs from its definition");
}

[[nodiscard]] bool fits(const Price& price) {
    const Budget limits=stx_priroda::budget(machine);
    const bool result=price.peak.integer<=limits.integer_values && price.peak.vector<=limits.vector_values;
    return result;
}

// Rules 1 and 2, written out again without using the gate's own helpers.
void obeys(const Graph& graph,const Decision& decision) {
    if (graph.blocks!=1U) return;
    const Budget limits=stx_priroda::budget(machine);
    const Price& old=decision.before;
    const Price& next=decision.proposed;
    // On the line a value without a register is in the time instead.
    const bool line=machine==Architecture::arm64_line;
    const Count held_i=line?std::min(old.peak.integer,limits.integer_values):old.peak.integer;
    const Count held_v=line?std::min(old.peak.vector,limits.vector_values):old.peak.vector;
    const Count holds_i=line?std::min(next.peak.integer,limits.integer_values):next.peak.integer;
    const Count holds_v=line?std::min(next.peak.vector,limits.vector_values):next.peak.vector;
    const Count old_i=over(old.peak.integer,limits.integer_values);
    const Count old_v=over(old.peak.vector,limits.vector_values);
    const Count new_i=over(next.peak.integer,limits.integer_values);
    const Count new_v=over(next.peak.vector,limits.vector_values);
    // By the published budget an order that fits beats one that does not.
    if (!line && (old_i || old_v) && !new_i && !new_v) {
        check(decision.verdict==Verdict::improved,"order that fits was refused");
        return;
    }
    const Tick old_lower=old.finish.minimum+old.evictions*eviction.minimum;
    const Tick old_upper=old.finish.padded+old.evictions*eviction.padded;
    const Tick lower=next.finish.minimum+next.evictions*eviction.minimum;
    const Tick upper=next.finish.padded+next.evictions*eviction.padded;
    const bool worse=lower>old_lower || upper>old_upper ||
                     (!line && (new_i>old_i || new_v>old_v));
    const bool better=lower<old_lower || (graph.bounded && upper<old_upper) ||
                      (!line && (new_i<old_i || new_v<old_v)) ||
                      (holds_i<=held_i && holds_v<=held_v && holds_i+holds_v<held_i+held_v);
    // What is wanted later is judged too, in the caller.
    check(!worse || decision.verdict==Verdict::rejected,"accepted a worse order");
    check(!better || decision.verdict!=Verdict::equal,"overlooked a better order");
}

void legal(const Graph& graph,const std::span<const Count> route) {
    std::vector<Count> place(graph.services.size(),absent);
    check(route.size()==place.size(),"route length");
    for (Count k=0U;k<route.size();++k) {
        check(route[k]<place.size() && place[route[k]]==absent,"not a permutation");
        place[route[k]]=k;
    }
    for (const Arc& arc : graph.arcs) check(place[arc.from.index]<place[arc.to.index],"broken dependence");
}

void random_windows(const Source source) {
    Random random{20261222U};
    Planner planner{source};
    Record record{};
    Count spanning=0U;
    const Budget limits=stx_priroda::budget(machine);
    for (Count trial=0U;trial<60000U;++trial) {
        const Count n=2U+random.below(trial%16U==0U?90U:18U);
        const Graph graph=draw(random,n,trial%3U==0U);
        describe(planner,graph,graph.arcs);
        const Decision decision=planner.settle();
        const std::vector<Count> route(planner.route().begin(),planner.route().end());
        obeys(graph,decision);
        legal(graph,route);
        bool still=true;
        for (Count k=0U;k<n;++k) still=still && route[k]==k;
        check(decision.verdict==Verdict::improved || still,"moved without a win");
        check(!decision.same_order || decision.verdict==Verdict::equal,"incoming order beats itself");
        // The stated delay is the first site's, at most 13 ticks for each
        // register, and the replay has to use the same one.
        Graph stated=graph;
        stated.services[0U]=planner.service(Site{0U});
        check(graph.bounded || stated.services[0U].padding>=limits.integer_values,"no stated delay");
        clocks(stated,route,planner.exits_kept());
        std::vector<Count> identity(n);
        for (Count k=0U;k<n;++k) identity[k]=k;
        clocks(stated,identity,planner.exits_before());
        const bool eased=machine==Architecture::arm64 && graph.blocks==1U && fits(decision.proposed) && !fits(decision.before);
        const Tick due=replay(stated,identity,false).delivered;
        const Tick due_late=replay(stated,identity,true).delivered;
        const Tick arrives=replay(stated,route,false).delivered;
        const Tick arrives_late=replay(stated,route,true).delivered;
        const Tick old_lost=decision.before.evictions;
        const Tick new_lost=decision.verdict==Verdict::improved?decision.proposed.evictions:old_lost;
        check(eased || (arrives+new_lost*eviction.minimum<=due+old_lost*eviction.minimum &&
                        arrives_late+new_lost*eviction.padded<=due_late+old_lost*eviction.padded),
              "a wanted result got later");
        check(replay(stated,identity,false).returns==decision.before.returns,"line returns differ");
        // No exit pays for another, on either clock.
        bool earlier=arrives<due || arrives_late<due_late;
        for (std::size_t k=0U;k<graph.blocks;++k) {
            const Tick lost=decision.before.evictions;
            const Tick loses=decision.verdict==Verdict::improved?decision.proposed.evictions:lost;
            const Exit& first=planner.exits_before()[k];
            const Exit& last=planner.exits_kept()[k];
            check(last.work<=first.work,"a way out runs more");
            earlier=earlier || last.work<first.work;
            const Dates old{first.finish.minimum+lost*eviction.minimum,first.finish.padded+lost*eviction.padded};
            const Dates kept{last.finish.minimum+loses*eviction.minimum,last.finish.padded+loses*eviction.padded};
            check(eased ||
                  (kept.minimum<=old.minimum && kept.padded<=old.padded),"an exit got later");
            earlier=earlier || kept.minimum<old.minimum || kept.padded<old.padded;
        }
        check(earlier || decision.verdict!=Verdict::improved ||
              decision.proposed.peak.integer<decision.before.peak.integer ||
              decision.proposed.peak.vector<decision.before.peak.vector || new_lost<old_lost ||
              decision.proposed.returns<decision.before.returns,"win without a gain");
        spanning+=static_cast<Count>(graph.blocks>1U && decision.verdict==Verdict::improved);
        // The committed route costs exactly what the record says it does.
        const Price kept=decision.verdict==Verdict::improved?decision.proposed:decision.before;
        check(same(planner.price(route),kept),"committed price differs");
        record.note(decision);
        std::vector<Arc> shuffled=graph.arcs;
        for (std::size_t k=shuffled.size();k>1U;--k)
            std::swap(shuffled[k-1U],shuffled[random.below(static_cast<Count>(k))]);
        describe(planner,graph,shuffled);
        const Decision again=planner.settle();
        check(std::equal(route.begin(),route.end(),planner.route().begin(),planner.route().end()),
              "edge order chose the route");
        check(same(again.before,decision.before) && same(again.proposed,decision.proposed),"unstable price");
    }
    check(record.windows==60000U && record.improved+record.equal+record.rejected==record.windows,"partition");
    check(spanning>1000U,"windows with branches never won");
    check(record.improved && record.equal && record.rejected,"a verdict was never reached");
    // A finish can rise for fewer evictions only where evictions are priced.
    check(record.relieved && (record.restored || !study().evictions),
          "a reason was never reached");
    check(record.committed.minimum<=record.before.minimum+record.restored_cost.minimum &&
          record.committed.padded<=record.before.padded+record.restored_cost.padded,
          "total rose");
    std::printf("%s, %s: windows %llu improved %llu equal %llu rejected %llu same %llu\n",
                machine==Architecture::arm64?"two starts":"line",source==Source::picker?"picker":"planner",
                static_cast<unsigned long long>(record.windows),static_cast<unsigned long long>(record.improved),
                static_cast<unsigned long long>(record.equal),static_cast<unsigned long long>(record.rejected),
                static_cast<unsigned long long>(record.same_order));
    std::printf("lower before %llu proposed %llu committed %llu\n",
                static_cast<unsigned long long>(record.before.minimum),
                static_cast<unsigned long long>(record.proposed.minimum),
                static_cast<unsigned long long>(record.committed.minimum));
}

// Work cannot hide beneath a call, however long the call is. The window
// costs the call plus whatever is issued on either side of it.
void sequence() {
    for (const Count duration : {1U,50U,4000000000U}) {
        Graph graph{};
        graph.services={Service{},Service{Lane::ordinary,duration,0U,0U},Service{Lane::product,12U,0U,0U}};
        graph.calls={false,true,false};
        graph.exported={true,true,true};
        graph.branches={false,false,false};
        graph.homes={0U,0U,0U};
        graph.lines={absent,absent,absent};
        Planner planner{Source::planner};
        describe(planner,graph,graph.arcs);
        const std::vector<Count> hidden{1U,2U,0U};
        check(planner.price(hidden).finish.minimum==Tick{duration}+12U,"call and later work");
        check(planner.present().finish.minimum==Tick{duration}+13U,"call and work on both sides");
    }
}

// Equal in cost and time: nothing is selected, whatever the site count.
void ties() {
    Graph graph{};
    for (Count k=0U;k<64U;++k) {
        graph.services.push_back(Service{});
        graph.calls.push_back(false);
        graph.exported.push_back(false);
        graph.branches.push_back(false);
        graph.homes.push_back(0U);
        graph.lines.push_back(absent);
    }
    Planner planner{Source::planner};
    describe(planner,graph,graph.arcs);
    const Decision decision=planner.settle();
    check(decision.verdict==Verdict::equal && decision.same_order,"tie moved");
    check(!planner.require(Site{4U},Site{4U},true) && !planner.require(Site{5U},Site{4U},true),
          "backward edge accepted");
}
} // namespace

// A route that breaks an edge never reaches the caller. The refusal here
// throws so the test can see it; the compiler's stops the compiler.
struct Refused final : std::runtime_error {
    explicit Refused(const char* reason) : std::runtime_error(reason) {}
};
void record_refusal(const char* reason) {
    throw Refused(reason);
}

[[nodiscard]] bool refused(Planner& planner,const std::span<const Count> route) {
    try {
        planner.check(route);
    } catch (const Refused&) {
        return true;
    }
    return false;
}

void bad_routes() {
    for (const Source source : {Source::picker,Source::planner}) {
        Planner planner(source,record_refusal);
        planner.begin(machine,4U,8U);
        check(planner.require(Site{0U},Site{1U},true),"edge 0 1");
        check(planner.require(Site{1U},Site{3U},false),"edge 1 3");
        check(planner.require(Site{0U},Site{2U},true),"edge 0 2");
        const std::array<Count,4> incoming{0U,1U,2U,3U};
        const std::array<Count,4> legal_move{0U,2U,1U,3U};
        const std::array<Count,4> reversed{1U,0U,2U,3U};
        const std::array<Count,4> ordering_only{0U,3U,2U,1U};
        const std::array<Count,4> repeated{0U,1U,1U,3U};
        const std::array<Count,4> outside{0U,1U,2U,4U};
        const std::array<Count,3> short_route{0U,1U,2U};
        check(!refused(planner,incoming),"incoming order refused");
        check(!refused(planner,legal_move),"legal order refused");
        check(refused(planner,reversed),"reversed completion edge accepted");
        check(refused(planner,ordering_only),"reversed ordering edge accepted");
        check(refused(planner,repeated),"repeated site accepted");
        check(refused(planner,outside),"site outside the window accepted");
        check(refused(planner,short_route),"short route accepted");
    }
    Planner planner(Source::picker);
    planner.begin(machine,2U,4U);
    check(planner.require(Site{0U},Site{1U},true),"edge 0 1");
    const std::array<Count,2> reversed{1U,0U};
    bool thrown=false;
    try {
        planner.check(reversed);
    } catch (const IllegalRoute&) {
        thrown=true;
    }
    check(thrown,"the default refusal did not throw");
}

// A pair that merges costs one place and one piece of work once adjacent,
// and the planner brings it together where the edges allow.
void pairs() {
    for (const Source source : {Source::picker,Source::planner}) {
        Planner planner(source);
        planner.begin(machine,3U,6U);
        for (Count k=0U;k<3U;++k) planner.service(Site{k})=Service{Lane::memory,4U,1U,0U};
        check(planner.link(Site{0U},Site{2U},true),"link refused");
        check(!planner.link(Site{0U},Site{1U},true),"second link from one site");
        check(!planner.link(Site{1U},Site{1U},true),"link to itself");
        const std::array<Count,3> apart{0U,1U,2U};
        const std::array<Count,3> together{0U,2U,1U};
        const Price open=planner.price(apart);
        const Price joined=planner.price(together);
        check(joined.work+1U==open.work,"a merged pair is one instruction");
        check(joined.finish.minimum<=open.finish.minimum,"a merged pair takes longer");
        const Decision decision=planner.settle();
        const std::span<const Count> route=planner.route();
        Count first=0U;
        Count second=0U;
        for (Count k=0U;k<route.size();++k) {
            if (route[k]==0U) first=k;
            if (route[k]==2U) second=k;
        }
        check(decision.verdict==Verdict::improved && second==first+1U,"pair left apart");
        check(decision.links==1U && decision.apart_before==1U && decision.apart_kept==0U,"link counts");
    }
    Planner planner(Source::planner);
    planner.begin(machine,3U,6U);
    check(planner.require(Site{0U},Site{1U},true) && planner.require(Site{1U},Site{2U},true),"edges");
    check(planner.link(Site{0U},Site{2U},true),"link refused");
    const Decision decision=planner.settle();
    check(decision.apart_kept==1U,"a pair brought together across an edge");
}

int main() {
    try {
        bad_routes();
        pairs();
        sequence();
        ties();
        for (const Architecture budget : {Architecture::arm64,Architecture::arm64_line}) {
            machine=budget;
            random_windows(Source::picker);
            random_windows(Source::planner);
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr,"gate: %s\n",error.what());
        return 1;
    }
    return 0;
}
