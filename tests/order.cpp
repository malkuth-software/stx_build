#include <stx_priroda/order.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <stdexcept>
#include <vector>

// The planner on a caller's own graph, checked by a replay written from the
// description in order.hpp alone.
namespace {
// Every allocation in this program, counted.
std::uint64_t allocations=0U;
}

void* operator new(const std::size_t size) {
    ++allocations;
    void* const memory=std::malloc(size?size:1U);
    if (memory==nullptr) throw std::bad_alloc();
    return memory;
}
// The library also asks without wanting an exception. All forms must agree.
void* operator new(const std::size_t size,const std::nothrow_t&) noexcept {
    ++allocations;
    return std::malloc(size?size:1U);
}
void operator delete(void* const memory,const std::nothrow_t&) noexcept { std::free(memory); }
void operator delete(void* const memory) noexcept { std::free(memory); }
void operator delete(void* const memory,std::size_t) noexcept { std::free(memory); }

namespace {
using namespace stx_priroda;
using dispatch::Lane;
using stalls::Dates;
using stalls::Decision;
using stalls::Edge;
using stalls::Flow;
using stalls::Grain;
using stalls::Graph;
using stalls::LiveIn;
using stalls::LiveOut;
using stalls::Planner;
using stalls::Row;

void require(const bool ok,const char* message) {
    if (!ok) throw std::logic_error(message);
}

struct SameSite {
    [[nodiscard]] bool operator()(const Site a,const Site b) const noexcept { return a.index==b.index; }
};
struct EarlierReader {
    [[nodiscard]] bool operator()(const Edge& a,const Edge& b) const noexcept {
        return a.reader.index<b.reader.index;
    }
};

struct Stream {
    std::uint64_t state{};
    [[nodiscard]] Count choose(const Count n) noexcept {
        state+=0x9e3779b97f4a7c15ULL;
        std::uint64_t value=state;
        value=(value^(value>>30U))*0xbf58476d1ce4e5b9ULL;
        value=(value^(value>>27U))*0x94d049bb133111ebULL;
        value^=value>>31U;
        const Count result=static_cast<Count>(((value>>32U)*n)>>32U);
        return result;
    }
    [[nodiscard]] bool chance(const Count percent) noexcept { return choose(100U)<percent; }
};

struct Held {
    Architecture architecture{};
    std::vector<Row> rows{};
    std::vector<Edge> edges{};
    std::vector<LiveIn> live_in{};
    std::vector<LiveOut> live_out{};
    Pressure through{};
    Count exits{};
    bool open{};
    Tick long_delay{};
    [[nodiscard]] Graph graph() const {
        Graph result{};
        result.architecture=architecture;
        result.rows=rows;
        result.edges=edges;
        result.live_in=live_in;
        result.live_out=live_out;
        result.through=through;
        result.exits=exits;
        result.open=open;
        result.long_delay=long_delay;
        return result;
    }
};

// A path through several blocks. Gates end a block and are exits with the
// values their other side wants. Drains stand for calls. Stores and gates
// stay in order, everything else is free between its edges.
[[nodiscard]] Held path(const Count n,const bool flows,Stream& stream) {
    Held held{};
    held.architecture=stream.chance(50U)?Architecture::arm64:Architecture::x86_64;
    held.open=stream.chance(50U);
    held.long_delay=stream.chance(50U)?0U:70U;
    const Count inputs=stream.choose(4U);
    for (Count k=0U;k<inputs;++k) {
        const Tick quick=stream.choose(6U);
        held.live_in.push_back(LiveIn{stream.chance(60U)?Bank::integer:Bank::vector,Dates{quick,quick+stream.choose(3U)}});
        held.edges.push_back(Edge{n+k,Site{stream.choose(n)},true});
        if (stream.chance(30U)) held.live_out.push_back(LiveOut{n+k,stalls::no_exit,0U,true});
    }
    held.through.integer=stream.choose(3U);
    Count wall=stalls::no_exit;
    for (Count i=0U;i<n;++i) {
        Row row{};
        const Count pick=stream.choose(100U);
        const Site here{i};
        row.bank=stream.chance(65U)?Bank::integer:Bank::vector;
        bool ordered=false;
        if (flows && pick<6U) {
            row.flow=Flow::gate;
            row.bank=Bank::none;
            ordered=true;
        } else if (flows && pick<11U) {
            row.flow=Flow::drain;
            row.minimum=5U+stream.choose(20U);
            ordered=true;
        } else if (pick<18U) {
            row.lane=Lane::memory;
            row.bank=Bank::none;
            ordered=true;
        } else if (pick<45U) {
            row.lane=Lane::memory;
            row.minimum=4U+stream.choose(5U);
            row.endless=stream.chance(10U);
            row.padding=stream.chance(15U)?stream.choose(9U):0U;
        } else if (pick<62U) {
            row.lane=Lane::product;
            row.minimum=stream.chance(80U)?3U:12U;
        }
        const Count reads=stream.choose(3U);
        for (Count k=0U;k<reads && i;++k) {
            const Count from=i-1U-stream.choose(std::min(i,9U));
            if (held.rows[from].bank==Bank::none) continue;
            held.edges.push_back(Edge{from,here,true});
            if (stream.chance(20U)) held.edges.push_back(Edge{from,here,stream.chance(50U)});
        }
        if (ordered) {
            if (wall!=stalls::no_exit) held.edges.push_back(Edge{wall,here,false});
            wall=i;
        }
        held.rows.push_back(row);
        if (row.flow!=Flow::gate) continue;
        held.live_out.push_back(LiveOut{i,held.exits,0U,false});
        for (Count k=0U;k<2U && i;++k) {
            const Count from=stream.choose(i);
            if (held.rows[from].bank==Bank::none) continue;
            held.edges.push_back(Edge{from,here,true});
            held.live_out.push_back(LiveOut{from,held.exits,stream.choose(12U),false});
        }
        ++held.exits;
    }
    for (Count i=0U;i<n;++i) {
        if (held.rows[i].bank==Bank::none || !stream.chance(8U)) continue;
        held.live_out.push_back(LiveOut{i,held.exits,stream.choose(6U),true});
    }
    ++held.exits;
    if (held.live_out.size()<held.exits) held.live_out.push_back(LiveOut{n-1U,held.exits-1U,0U,false});
    if (!stream.chance(30U)) return held;
    for (std::size_t k=held.edges.size();k>1U;--k)
        std::swap(held.edges[k-1U],held.edges[stream.choose(static_cast<Count>(k))]);
    return held;
}

struct Measured {
    Tick finish{};
    Pressure peak{};
    std::vector<Tick> exits{};
};

[[nodiscard]] Measured replay(const Held& held,const std::vector<Count>& order,const bool slow) {
    const Budget limits=budget(held.architecture);
    const Count n=static_cast<Count>(held.rows.size());
    const std::size_t total=n+held.live_in.size();
    Tick longest=1U;
    for (const Row& row : held.rows) longest=std::max(longest,Tick{row.minimum}+(row.endless?0U:row.padding));
    const Tick unknown=held.long_delay?held.long_delay:longest*limits.integer_values;
    std::vector<Count> place(n,stalls::no_exit);
    require(order.size()==n,"extent");
    for (Count k=0U;k<n;++k) {
        require(order[k]<n && place[order[k]]==stalls::no_exit,"permutation");
        place[order[k]]=k;
    }
    // Last holding reader of each value by new position, or the end.
    std::vector<std::int64_t> last(total,-1);
    for (const Edge& edge : held.edges) {
        if (edge.value<n) require(place[edge.value]<place[edge.reader.index],"edge broken");
        if (edge.holds) last[edge.value]=std::max<std::int64_t>(last[edge.value],place[edge.reader.index]);
    }
    for (const LiveOut& out : held.live_out) if (out.holds) last[out.value]=n;
    std::vector<Tick> done(total,0U);
    for (std::size_t k=0U;k<held.live_in.size();++k)
        done[n+k]=slow?held.live_in[k].arrival.padded:held.live_in[k].arrival.minimum;
    Measured result{};
    std::vector<Count> issued{};
    std::vector<Count> memory{};
    std::vector<Count> product{};
    Tick now=0U;
    Tick barrier=0U;
    for (const Count site : order) {
        const Row& row=held.rows[site];
        Tick at=std::max(now,barrier);
        if (row.flow==Flow::drain) at=std::max(at,result.finish);
        for (const Edge& edge : held.edges)
            if (edge.reader.index==site) at=std::max(at,done[edge.value]);
        while (true) {
            if (issued.size()<=at) {
                issued.resize(at+1U,0U);
                memory.resize(at+1U,0U);
                product.resize(at+1U,0U);
            }
            const bool full=issued[at]==limits.issue || (row.lane==Lane::memory && memory[at]==limits.memory) ||
                            (row.lane==Lane::product && product[at]);
            if (!full) break;
            ++at;
        }
        ++issued[at];
        memory[at]+=static_cast<Count>(row.lane==Lane::memory);
        product[at]+=static_cast<Count>(row.lane==Lane::product);
        now=at;
        done[site]=at+row.minimum;
        if (slow) done[site]+=row.endless?unknown:row.padding;
        if (row.flow!=Flow::plain) barrier=std::max(barrier,done[site]);
        result.finish=std::max(result.finish,done[site]);
    }
    for (Count g=0U;g<=n;++g) {
        // After g sites: born before it and read at or after position g.
        Pressure live=held.through;
        for (std::size_t v=0U;v<total;++v) {
            const Bank bank=v<n?held.rows[v].bank:held.live_in[v-n].bank;
            const bool born=v>=n || place[v]<g;
            if (!born || last[v]<static_cast<std::int64_t>(g)) continue;
            live.integer+=static_cast<Count>(bank==Bank::integer);
            live.vector+=static_cast<Count>(bank==Bank::vector);
        }
        result.peak.integer=std::max(result.peak.integer,live.integer);
        result.peak.vector=std::max(result.peak.vector,live.vector);
    }
    result.exits.assign(held.exits,0U);
    for (const LiveOut& out : held.live_out)
        if (out.value<n && out.exit!=stalls::no_exit)
            result.exits[out.exit]=std::max(result.exits[out.exit],done[out.value]+out.demand);
    return result;
}

[[nodiscard]] Tick over(const Count live,const Count limit) {
    const Tick result=std::max(live,limit)-limit;
    return result;
}

// One if the order changed.
Count check(const Held& held,const Decision& decision) {
    const Count n=static_cast<Count>(held.rows.size());
    std::vector<Count> order(n);
    for (Count i=0U;i<n;++i) order[i]=i;
    const Measured was=replay(held,order,false);
    const Measured then=replay(held,order,true);
    require(decision.before.time.lower()==was.finish && decision.before.stretch==then.finish &&
            decision.before.peak.integer==was.peak.integer && decision.before.peak.vector==was.peak.vector,
            "price before");
    if (decision.order.empty()) {
        require(decision.after.time.lower()==was.finish,"unchanged price");
        return 0U;
    }
    for (Count i=0U;i<n;++i) order[i]=decision.order[i].index;
    const Measured now=replay(held,order,false);
    const Measured late=replay(held,order,true);
    require(decision.after.time.lower()==now.finish && decision.after.stretch==late.finish &&
            decision.after.peak.integer==now.peak.integer && decision.after.peak.vector==now.peak.vector,
            "price after");
    const Budget limits=budget(held.architecture);
    const Tick old_i=over(was.peak.integer,limits.integer_values);
    const Tick old_v=over(was.peak.vector,limits.vector_values);
    const Tick new_i=over(now.peak.integer,limits.integer_values);
    const Tick new_v=over(now.peak.vector,limits.vector_values);
    if (!new_i && !new_v && (old_i || old_v)) return 1U;
    require(new_i<=old_i && new_v<=old_v,"excess rose");
    require(now.finish<=was.finish && late.finish<=then.finish,"finish rose");
    bool earlier=false;
    for (Count e=0U;e<held.exits;++e) {
        require(now.exits[e]<=was.exits[e] && late.exits[e]<=then.exits[e],"an exit got later");
        earlier|=now.exits[e]<was.exits[e] || late.exits[e]<then.exits[e];
    }
    const bool fewer=now.peak.integer+now.peak.vector<was.peak.integer+was.peak.vector;
    require(earlier || fewer || now.finish<was.finish || late.finish<then.finish || new_i+new_v<old_i+old_v,
            "changed for nothing");
    return 1U;
}

void arbitrary() {
    Stream stream{17U};
    Planner planner{};
    Count changed=0U;
    Count exits=0U;
    constexpr Count cases=6000U;
    for (Count k=0U;k<cases;++k) {
        const Held held=path(2U+stream.choose(k%10U==0U?120U:28U),k%3U!=0U,stream);
        const Grain grain=k%2U?Grain::site:Grain::block;
        const Decision decision=planner.order(held.graph(),grain);
        changed+=check(held,decision);
        exits+=held.exits;
        // A planner that has seen other windows decides as a new one does.
        Planner fresh{};
        const Decision again=fresh.order(held.graph(),grain);
        require(std::equal(decision.order.begin(),decision.order.end(),again.order.begin(),again.order.end(),
                           SameSite{}),"history changed an order");
    }
    require(!planner.audit().overruns,"storage ledger broke its promise");
    require(changed>cases/4U,"hardly anything was reordered");
    std::printf("%u graphs with gates, drains, late inputs and %u exits replayed, %u reordered\n",cases,exits,changed);
}

// The short answer for a window at its bound against the full path, which
// takes over when the edges are not in order.
void glance() {
    Stream stream{23U};
    Planner planner{};
    Count settled=0U;
    for (Count k=0U;k<4000U;++k) {
        Held held=path(2U+stream.choose(14U),false,stream);
        for (Row& row : held.rows) {
            row.endless=false;
            row.padding=0U;
        }
        for (LiveIn& value : held.live_in) value.arrival.padded=value.arrival.minimum;
        std::stable_sort(held.edges.begin(),held.edges.end(),
                         EarlierReader{});
        const Count before=planner.audit().settled;
        const Decision quick=planner.order(held.graph());
        const bool stopped=planner.audit().settled!=before;
        const Claim price=quick.after;
        const bool same_order=quick.order.empty();
        std::reverse(held.edges.begin(),held.edges.end());
        const Decision full=planner.order(held.graph());
        const bool agreed=planner.audit().settled-before==(stopped?2U:0U);
        require(agreed,"the two paths disagree on the bound");
        if (!stopped) continue;
        ++settled;
        require(same_order && full.order.empty() && full.after.time.lower()==price.time.lower() &&
                full.after.peak.integer==price.peak.integer && full.after.peak.vector==price.peak.vector,
                "the two paths disagree on the price");
    }
    require(settled>400U,"too few windows at the bound");
    std::printf("%u windows at their bound recognized alike by both paths\n",settled);
}

// Left alone, the planner uses strands from the stated size on.
void sizes() {
    Stream stream{41U};
    Planner planner{};
    Count strands=0U;
    for (Count k=0U;k<60U;++k) {
        const Count n=k%2U?stalls::strand_sites:stalls::strand_sites-1U;
        const Held held=path(n,false,stream);
        const Count before=planner.audit().blocks;
        const Decision chosen=planner.order(held.graph());
        const Count used=planner.audit().blocks-before;
        require(k%2U || !used,"strands below their size");
        strands+=static_cast<Count>(used!=0U);
        const std::vector<Site> order(chosen.order.begin(),chosen.order.end());
        const Decision same=planner.order(held.graph(),k%2U?Grain::block:Grain::site);
        require(std::equal(order.begin(),order.end(),same.order.begin(),same.order.end(),SameSite{}),"automatic grain");
    }
    require(strands>10U,"strands never used");
    std::puts("strands used from their stated size on");
}

void storage() {
    Stream stream{31U};
    std::vector<Held> windows{};
    for (Count k=0U;k<400U;++k) windows.push_back(path(2U+stream.choose(90U),k%3U!=0U,stream));
    Planner planner{};
    for (const Held& held : windows) static_cast<void>(planner.order(held.graph(),Grain::block));
    const std::uint64_t before=allocations;
    for (const Held& held : windows) static_cast<void>(planner.order(held.graph(),Grain::block));
    require(allocations==before,"allocated after warm-up");
    std::puts("no allocation once the planner has seen the largest window");
}

[[nodiscard]] bool refuses(Planner& planner,const Held& held) {
    try {
        static_cast<void>(planner.order(held.graph()));
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

void malformed() {
    Planner planner{};
    Held good{};
    good.rows.assign(3U,Row{Lane::ordinary,Flow::plain,Bank::integer,false,1U,0U});
    good.edges={Edge{0U,Site{1U},true},Edge{1U,Site{2U},true}};
    good.live_out={LiveOut{2U}};
    require(planner.order(good.graph()).order.empty(),"a chain has one order");
    Held bad=good;
    bad.edges[0]=Edge{2U,Site{1U},true};
    require(refuses(planner,bad),"result read by an earlier row");
    bad=good;
    bad.edges[0]=Edge{7U,Site{1U},true};
    require(refuses(planner,bad),"unknown value");
    bad=good;
    bad.edges[1]=Edge{1U,Site{3U},true};
    require(refuses(planner,bad),"unknown reader");
    bad=good;
    bad.rows[1].minimum=0U;
    require(refuses(planner,bad),"free service");
    bad=good;
    bad.live_out[0].exit=0U;
    require(refuses(planner,bad),"unknown exit");
    bad=good;
    bad.rows.clear();
    require(refuses(planner,bad),"empty window");
    bad=good;
    bad.rows[0].minimum=0xffffffffU;
    bool refused=false;
    try {
        static_cast<void>(planner.order(bad.graph()));
    } catch (const std::length_error&) {
        refused=true;
    }
    require(refused && planner.audit().refused==1U,"work beyond the clock");
    require(planner.order(good.graph()).before.time.lower()==3U,"unusable after a refusal");
    std::puts("malformed graphs refused");
}
} // namespace

[[nodiscard]] std::vector<Count> placed(const Count n,const Decision& decision) {
    std::vector<Count> place(n);
    for (Count k=0U;k<n;++k) place[decision.order.empty()?k:decision.order[k].index]=k;
    return place;
}

// Linked sites come together wherever the edges allow, in the given order,
// and the order stays legal.
void linked() {
    using stalls::Link;
    std::vector<Row> rows(5U,Row{});
    std::vector<Edge> edges{Edge{1U,Site{3U},true}};
    std::vector<LiveOut> out{LiveOut{4U,stalls::no_exit,0U,true}};
    std::vector<Link> links{Link{Site{0U},Site{3U}}};
    Graph graph{};
    graph.architecture=Architecture::arm64_line;
    graph.rows=rows;
    graph.edges=edges;
    graph.live_out=out;
    graph.links=links;
    Planner planner{};
    std::vector<Count> place=placed(5U,planner.order(graph));
    require(place[3U]==place[0U]+1U && place[1U]<place[3U],"link not brought together");
    edges.push_back(Edge{0U,Site{1U},false});
    graph.edges=edges;
    place=placed(5U,planner.order(graph));
    require(place[0U]<place[1U] && place[1U]<place[3U],"link brought together across an edge");
    require(planner.audit().apart==1U,"blocked link not counted");
    links.assign(1U,Link{Site{2U},Site{2U}});
    graph.links=links;
    bool refused=false;
    try {
        static_cast<void>(planner.order(graph));
    } catch (const std::invalid_argument&) {
        refused=true;
    }
    require(refused,"malformed link accepted");

    Stream stream{29U};
    Count together=0U;
    Count given=0U;
    for (Count k=0U;k<3000U;++k) {
        Held held=path(4U+stream.choose(40U),k%3U!=0U,stream);
        const Count n=static_cast<Count>(held.rows.size());
        std::vector<unsigned char> used(n,0U);
        links.clear();
        for (Count j=0U;j<3U;++j) {
            const Count a=stream.choose(n);
            const Count b=stream.choose(n);
            if (a==b || (used[a]&1U) || (used[b]&2U)) continue;
            used[a]|=1U;
            used[b]|=2U;
            links.push_back(Link{Site{a},Site{b}});
        }
        Graph described=held.graph();
        described.links=links;
        Planner fresh{};
        const Decision decision=fresh.order(described,k%2U?Grain::site:Grain::block);
        place=placed(n,decision);
        for (const Edge& edge : held.edges) {
            if (edge.value<n) require(place[edge.value]<place[edge.reader.index],"a link broke an edge");
        }
        Count here=0U;
        for (const Link& link : links) here+=static_cast<Count>(place[link.second.index]==place[link.first.index]+1U);
        require(fresh.audit().apart+here==links.size(),"apart miscounted");
        together+=here;
        given+=static_cast<Count>(links.size());
    }
    std::printf("%u of %u random links together, every edge kept\n",together,given);
}

int main() {
    try {
        linked();
        malformed();
        arbitrary();
        glance();
        sizes();
        storage();
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
