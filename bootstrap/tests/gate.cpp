// The gate alone, over graphs drawn at random. Each property holds for
// every window, so a defect in one shape shows up without a test for it.
#include "gate.hpp"
#include <algorithm>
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
    return graph;
}

// Edges are given in the stated order. The answer may not depend on it.
void describe(Planner& planner,const Graph& graph,const std::span<const Arc> arcs) {
    const Count n=static_cast<Count>(graph.services.size());
    planner.begin(Architecture::arm64,n);
    Residency& ledger=planner.values();
    ledger.reset(Architecture::arm64,n,static_cast<Count>(arcs.size())+n);
    std::vector<Version> values{};
    for (Count k=0U;k<n;++k) {
        planner.service(Site{k})=graph.services[k];
        if (graph.calls[k]) planner.drain(Site{k});
        values.push_back(ledger.define(Site{k},k%5U==0U?Bank::vector:Bank::integer));
    }
    for (Count k=0U;k<n;++k) {
        for (const Arc& arc : graph.arcs) {
            if (arc.to.index==k && arc.completion) ledger.read(Site{k},values[arc.from.index]);
        }
        if (graph.exported[k]) ledger.retain(values[k]);
    }
    for (const Arc& arc : arcs) check(planner.require(arc.from,arc.to,arc.completion),"refused edge");
    if (!graph.bounded) planner.unbounded();
}

[[nodiscard]] bool same(const Price& a,const Price& b) {
    const bool equal=a.finish.minimum==b.finish.minimum && a.finish.padded==b.finish.padded &&
                     a.peak.integer==b.peak.integer && a.peak.vector==b.peak.vector &&
                     a.peak.unresolved==b.peak.unresolved;
    return equal;
}

[[nodiscard]] Count over(const Count live,const Count limit) {
    const Count excess=live>limit?live-limit:0U;
    return excess;
}

// Rules 1 and 2, written out again without using the gate's own helpers.
void obeys(const Graph& graph,const Decision& decision) {
    const Budget limits=stx_priroda::budget(Architecture::arm64);
    const Price& old=decision.before;
    const Price& next=decision.proposed;
    const Count old_i=over(old.peak.integer,limits.integer_values);
    const Count old_v=over(old.peak.vector,limits.vector_values);
    const Count new_i=over(next.peak.integer,limits.integer_values);
    const Count new_v=over(next.peak.vector,limits.vector_values);
    const bool worse=next.finish.minimum>old.finish.minimum || next.finish.padded>old.finish.padded ||
                     new_i>old_i || new_v>old_v;
    const bool better=next.finish.minimum<old.finish.minimum ||
                      (graph.bounded && next.finish.padded<old.finish.padded) || new_i<old_i || new_v<old_v;
    const Verdict expected=worse?Verdict::rejected:better?Verdict::improved:Verdict::equal;
    check(decision.verdict==expected,"verdict breaks the rules");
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

void random_windows() {
    Random random{20261222U};
    Planner planner{};
    Record record{};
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
    check(record.improved && record.equal && record.rejected,"a verdict was never reached");
    check(record.rejected_lower && record.rejected_upper && record.rejected_live && record.relieved,
          "a reason was never reached");
    check(record.committed.minimum<=record.before.minimum && record.committed.padded<=record.before.padded,
          "total rose");
    std::printf("windows %llu improved %llu equal %llu rejected %llu same %llu\n",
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
        Planner planner{};
        describe(planner,graph,graph.arcs);
        const std::vector<Count> hidden{1U,2U,0U};
        check(planner.price(hidden).finish.minimum==Tick{duration}+12U,"call and later work");
        check(planner.incoming().finish.minimum==Tick{duration}+13U,"call and work on both sides");
    }
}

// Equal in cost and time: nothing is selected, whatever the site count.
void ties() {
    Graph graph{};
    for (Count k=0U;k<64U;++k) {
        graph.services.push_back(Service{});
        graph.calls.push_back(false);
        graph.exported.push_back(false);
    }
    Planner planner{};
    describe(planner,graph,graph.arcs);
    const Decision decision=planner.settle();
    check(decision.verdict==Verdict::equal && decision.same_order,"tie moved");
    check(!planner.require(Site{4U},Site{4U},true) && !planner.require(Site{5U},Site{4U},true),
          "backward edge accepted");
}
} // namespace

int main() {
    try {
        sequence();
        ties();
        random_windows();
    } catch (const std::exception& error) {
        std::fprintf(stderr,"gate: %s\n",error.what());
        return 1;
    }
    return 0;
}
