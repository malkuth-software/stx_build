#include "window.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace {
using namespace stx_machine;

void require(const bool ok,const char* why) {
    if (!ok) throw std::logic_error(why);
}

void transfers() {
    constexpr std::array<Count,2> lines{64U,128U};
    for (const Count line : lines) {
        for (Count alignment=1;alignment<=256U;alignment*=2U) {
            for (Count width=1U;width<513U;++width) {
                const Access access{Bytes{width},Bytes{alignment}};
                const Lines span=std::get<Lines>(footprint(access,Bytes{line}));
                Count lo=1000U;
                Count hi=0U;
                for (Count offset=0;offset<line;offset+=alignment) {
                    const Count actual=1U+(offset+width-1U)/line;
                    lo=std::min(lo,actual);
                    hi=std::max(hi,actual);
                }
                require(span.minimum==lo && span.maximum==hi,"line count");
            }
        }
    }
    const Bytes line{64U};
    const Access aligned{Bytes{128U},Bytes{64U}};
    const Times d=std::get<Times>(duration(Unit::read,aligned,Transfers{line}));
    require(d.low==8U && d.usual==16U && d.high==600U,"two-line read");
    require(std::get<Failure>(footprint(Access{},line))==Failure::unknown_width,"unknown width");
    require(std::get<Failure>(footprint(aligned,Bytes{}))==Failure::unknown_line,"unknown line");
    const Access huge{Bytes{std::numeric_limits<std::uint64_t>::max()},Bytes{1U}};
    require(std::get<Failure>(footprint(huge,line))==Failure::overflow,"overflow");
    require(std::get<Failure>(footprint(Access{line,Bytes{3U}},line))==Failure::shape,"alignment");
}

[[nodiscard]] Operation job(const Unit kind,const Mask parents,const Times cost) {
    return Operation{parents,parents,kind,cost};
}

void counterexample() {
    Graph g{};
    g.architecture=Architecture::arm64;
    g.size=3U;
    g.nodes[0]=job(Unit::read,0U,Times{4,8,300});
    g.nodes[1]=g.nodes[0];
    g.nodes[2]=job(Unit::simple,flag(1),Times{1,1,1});
    const Sequence first=original(g.size);
    Sequence second=first;
    std::swap(second.sites[0],second.sites[1]);
    for (const Mask slow : {0U,3U}) {
        const Clock a=std::get<Clock>(extreme(g,first,slow));
        const Clock b=std::get<Clock>(extreme(g,second,slow));
        require(a.finish==b.finish+1U,"equal latency endpoint");
    }
    const Difference d=std::get<Difference>(compare(g,first,second));
    require(d.worst.finish==1 && d.worst_finish==1U,"mixed miss");
    require(std::get<Failure>(Plan::screen(g,first,second))==Failure::regression,"unwise swap");
    g.nodes[1].prior=flag(0);
    require(!legal(g,second),"non-data edge");
    g.nodes[1].prior=0U;
    second.sites[1]=second.sites[0];
    require(!legal(g,second),"duplicate");
    second.sites[1].index=extent;
    require(!legal(g,second),"range");
    g.nodes[1].wait=flag(0);
    require(!legal(g,first),"unbacked dependent");
    Graph long_chain{};
    long_chain.size=7;
    for (Count i=0;i<7U;++i) long_chain.nodes[i]=job(Unit::read,i?flag(i-1U):0U,Times{4,8,300});
    require(std::get<Failure>(compare(long_chain,original(7U),original(7U)))==Failure::paths,
            "large response surface must abstain");
}

void predicate() {
    Graph g{};
    g.architecture=Architecture::arm64;
    g.size=4U;
    g.predicate=flag(2);
    for (Count i=0;i<g.size;++i) g.nodes[i]=job(Unit::simple,0U,Times{1,1,1});
    g.nodes[3]=job(Unit::simple,flag(0),Times{1,1,1});
    Workspace w{};
    const Sequence result=std::get<Sequence>(w.suggest(g,Goal::predicate));
    const Plan plan=std::get<Plan>(Plan::screen(g,original(4),result));
    require(plan.difference().baseline.predicate==2U && plan.difference().proposal.predicate==1U,
            "earlier predicate");
    require(plan.difference().worst.finish==0,"predicate may not delay finish");
    g.nodes[2].prior=flag(0)|flag(1);
    require(!legal(g,result),"predicate cannot bypass mandatory input");
}

using Delays=std::array<Count,extent>;
// Slow independent forward clock. Capacity is checked against all
// previous launches at this date, including ordering without data flow.
[[nodiscard]] Clock reference(const Graph& g,const Sequence& order,const Delays& cost) {
    const stx_priroda::Budget limit=stx_priroda::budget(g.architecture);
    Delays finish{};
    Count tick=0U;
    Count launched=0U;
    Count memory=0U;
    Count product=0U;
    Count stores=0U;
    Clock end{};
    for (Count k=0;k<order.size;++k) {
        const Count i=order.sites[k].index;
        const Operation& op=g.nodes[i];
        Count ready=std::max(tick,op.release);
        for (Count j=0;j<g.size;++j) {
            if (op.wait&flag(j)) {
                require(finish[j]>0,"edge order");
                ready=std::max(finish[j],ready);
            }
        }
        const bool store=op.kind==Unit::write;
        const bool mem=store || op.kind==Unit::read;
        const bool mul=op.kind==Unit::product || op.kind==Unit::divide;
        if (ready==tick && (launched==limit.issue || (mem && memory==limit.memory) ||
            (mul && product) || (store && stores))) ++ready;
        if (ready!=tick) {
            launched=0U;
            memory=0U;
            product=0U;
            stores=0U;
            tick=ready;
        }
        ++launched;
        memory+=static_cast<Count>(mem);
        product+=static_cast<Count>(mul);
        stores+=static_cast<Count>(store);
        finish[i]=tick+cost[i];
        end.finish=std::max(end.finish,finish[i]+op.demand);
        if (g.predicate&flag(i)) end.predicate=std::max(end.predicate,finish[i]);
    }
    return end;
}

struct Samples {
    std::uint64_t state{1932501U};
    [[nodiscard]] Count draw(const Count n) {
        state=state*6364136223846793005ULL+1442695040888963407ULL;
        const Count k=static_cast<Count>(((state>>32U)*n)>>32U);
        return k;
    }
};

void match(const Decision& standard,const Decision& answer) {
    const Plan* before=std::get_if<Plan>(&standard);
    const Plan* after=std::get_if<Plan>(&answer);
    require((before!=nullptr)==(after!=nullptr),"admission differs");
    if (!before || !after) return;
    require((*before).size()==(*after).size(),"rank width");
    for (Count i=0;i<(*before).size();++i)
        require((*before).rank(Site{i})==(*after).rank(Site{i}),"rank differs");
    const Difference a=(*before).difference();
    const Difference b=(*after).difference();
    require(a.worst.finish==b.worst.finish && a.worst.predicate==b.worst.predicate,"bound differs");
    require(a.proposal.finish==b.proposal.finish && a.proposal.predicate==b.proposal.predicate,
            "price differs");
}

void verify_entry(const Graph& graph,Workspace& work,RankTable& table) {
    const Decision reference_plan=work.advise(graph);
    const Decision cached=table.advise(graph,work);
    match(reference_plan,cached);
}

void collisions() {
    Workspace work{};
    RankTable table{};
    Graph g{};
    g.size=3U;
    g.nodes[0]=job(Unit::simple,0U,Times{1,1,1});
    g.nodes[1]=job(Unit::read,0U,Times{4,8,300});
    g.nodes[2]=job(Unit::simple,flag(1),Times{1,1,1});
    verify_entry(g,work,table);
    verify_entry(g,work,table);
    require(table.counts().hits==1U,"expected reuse");
    // These all intentionally address the same slot.
    g.nodes[1].time.high=301U;
    verify_entry(g,work,table);
    g.nodes[1].time.low=3U;
    verify_entry(g,work,table);
    g.nodes[1].time.usual=7U;
    verify_entry(g,work,table);
    g.nodes[2].release=100U;
    verify_entry(g,work,table);
    g.nodes[0].demand=30U;
    verify_entry(g,work,table);
    g.architecture=Architecture::x86_64;
    verify_entry(g,work,table);
    const Reuse counts=table.counts();
    require(counts.hits==1U && counts.evictions==6U,"reused unequal graph");
    g.size=extent+1U;
    require(std::get<Failure>(table.advise(g,work))==Failure::shape,"oversize table access");
}

void compare_grid() {
    Workspace workspace{};
    RankTable table{};
    Samples random{};
    Count trials=0;
    Count changed=0U;
    for (Count z=0;z<4000U;++z) {
        Graph g{};
        g.size=4U+random.draw(18U);
        g.architecture=(z&1U)?Architecture::arm64:Architecture::x86_64;
        Count inputs=0U;
        Count combinations=1U;
        for (Count i=0;i<g.size;++i) {
            const Unit kind=static_cast<Unit>(random.draw(5U));
            Operation& op=g.nodes[i];
            op.kind=kind;
            if (i) {
                op.prior=random.draw(flag(i));
                op.wait=random.draw(flag(i))&op.prior;
            }
            op.release=random.draw(6U);
            op.demand=random.draw(8U);
            const Count charge=1U+random.draw(9U);
            op.time=Times{charge,charge,charge};
            if (inputs<4U && (kind==Unit::read || kind==Unit::write)) {
                op.time=Times{2,3,5};
                ++inputs;
                combinations*=4U;
            }
        }
        g.predicate=flag(random.draw(g.size))|flag(random.draw(g.size));
        const Sequence before=original(g.size);
        const Proposal ranked=workspace.suggest(g,Goal::predicate);
        const Decision reference_plan=Plan::screen(g,before,std::get<Sequence>(ranked));
        match(reference_plan,workspace.advise(g));
        match(reference_plan,table.advise(g,workspace));
        match(reference_plan,table.advise(g,workspace));
        const Sequence after=std::get<Sequence>(workspace.suggest(g,static_cast<Goal>(z%3U)));
        require(legal(g,after),"candidate violates edge");
        const Difference diff=std::get<Difference>(compare(g,before,after));
        bool moved=false;
        for (Count i=0;i<g.size;++i) moved|=after.sites[i].index!=i;
        changed+=static_cast<Count>(moved);
        Delta maxdelta{-1000000,-1000000};
        for (Count k=0;k<combinations;++k) {
            Delays cost{};
            Count digits=k;
            for (Count i=0;i<g.size;++i) {
                const Times fixed=g.nodes[i].time;
                cost[i]=fixed.low;
                if (fixed.high!=fixed.low) {
                    cost[i]+=digits%4U;
                    digits/=4U;
                }
            }
            const Clock a=reference(g,before,cost);
            const Clock b=reference(g,after,cost);
            maxdelta.finish=std::max(maxdelta.finish,static_cast<int>(b.finish)-static_cast<int>(a.finish));
            maxdelta.predicate=std::max(maxdelta.predicate,static_cast<int>(b.predicate)-static_cast<int>(a.predicate));
            ++trials;
        }
        require(diff.worst.finish==maxdelta.finish && diff.worst.predicate==maxdelta.predicate,"incorrect worst case");
    }
    require(changed>100U,"insufficient scheduling activity");
    std::printf("4000 graphs, %u changed, %u latency assignments matched\n",changed,trials);
}
}

int main() {
    try {
        transfers();
        counterexample();
        predicate();
        collisions();
        compare_grid();
        std::puts("memory bounds, mixed delays, predicates and precedence checked");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr,"%s\n",e.what());
        return 1;
    }
}
