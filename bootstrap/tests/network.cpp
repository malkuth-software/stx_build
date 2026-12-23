#include "index.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace stx_boot;

void check(const bool passed,const char* name) {
    if (!passed) throw std::logic_error(name);
}

void depths() {
    constexpr Index n=100001U;
    std::vector<Link> links{};
    links.reserve(n-1U);
    for (Index i=1U;i<n;++i) links.push_back(Link{Unit{i-1U},Unit{i}});
    std::vector<Weight> times(n,Weight{1U,1U});
    Network network{};
    network.build(n,links);
    const Summary summary=network.propagate(times);
    check(summary.depth==n && summary.resolved==n-1U,"truncated chain");
    for (Index i=0U;i<n;++i) {
        const Weight& value=times[i];
        check(value.chain==n-i && value.work==n-i && value.incoming==i,"lost context");
    }
}

void recursive_group() {
    const std::array<Link,6> links{Link{{0},{1}},Link{{1},{2}},Link{{2},{1}},
                                   Link{{2},{3}},Link{{2},{3}},Link{{4},{4}}};
    std::array<Weight,5> times{Weight{1U,1U},Weight{2U,2U},Weight{3U,3U},
                               Weight{4U,4U},Weight{8U,8U}};
    Network network{};
    network.build(5U,links);
    const Summary summary=network.propagate(times);
    check(summary.cycles==2U && summary.internal_edges==3U,"cycles");
    check(summary.depth==3U && summary.components==4U,"condensation");
    check(times[1].work==13U && times[1].chain==9U,"repeated invocation");
    check(times[0].work==14U && times[0].chain==10U,"ancestor");
    check(times[0].flags==recursive && times[3].flags==0U,"recursion marker");
    check(times[3].incoming==2U && times[4].incoming==0U,"external context");
    network.build(0U,{});
    check(network.propagate({}).components==0U,"empty graph");
    try {
        network.build(1U,links);
        throw std::logic_error("accepted missing node");
    } catch (const std::invalid_argument&) {}
}

void density() {
    constexpr Index n=256U;
    std::vector<Link> links{};
    for (Index i=1U;i<n;++i) {
        links.push_back(Link{{i-1U},{i}});
        links.push_back(Link{{i-1U},{i}});
    }
    std::vector<Weight> times(n,Weight{1U,1U});
    Network network{};
    network.build(n,links);
    const Summary summary=network.propagate(times);
    check(summary.depth==n && times.front().chain==n,"saturation stopped traversal");
    check(times.front().work==std::numeric_limits<Cost>::max(),"mass wrapped");
    check(times.front().flags&saturated,"missing saturation flag");
    check(times.back().incoming==n-1U,"lost upstream demand");
}

// scale(c,visits(f,e)) against c*f/e wherever that product fits.
void weights() {
    constexpr Cost most=std::numeric_limits<Cost>::max();
    check(visits(7U,7U).parts==one_visit && visits(0U,9U).parts==0U,"whole visits");
    check(visits(most,1U).parts==visit_limit && visits(most,most).parts==one_visit,"visit extremes");
    check(scale(most,Visits{one_visit})==most && scale(most,Visits{one_visit+1U})==most,"weight saturation");
    Cost state=1U;
    for (Index trial=0U;trial<200000U;++trial) {
        state=state*6364136223846793005ULL+1442695040888963407ULL;
        const Cost entry=1U+((state>>20U)&0xffffU);
        const Cost frequency=(state>>36U)&0xfffffU;
        const Cost cost=(state>>8U)&0xfffU;
        const Cost exact=cost*frequency/entry;
        const Cost weighted=scale(cost,visits(frequency,entry));
        // Rounding down twice loses less than one tick here.
        check(weighted<=exact && exact-weighted<=1U,"weighted cost");
        // The same ratio at the top of the range gives nearly the same visits.
        const Cost scaled=visits(frequency<<40U,entry<<40U).parts;
        const Cost plain=visits(frequency,entry).parts;
        check(plain>=scaled?plain-scaled<=1U:scaled-plain<=1U,"wide frequencies");
    }
}

void dictionary() {
    const std::string name="symbol";
    Header h{protocol,2U,sizeof(Header)+2U*sizeof(Slot)+name.size()};
    std::string bytes(static_cast<std::size_t>(h.bytes),'\0');
    std::memcpy(bytes.data(),&h,sizeof(h));
    const Cost code=symbol_key(name);
    const Cost pos=sizeof(Header)+(code&1U)*sizeof(Slot);
    Slot value{code,0U,6U,0U,Weight{12U,9U,3U,5U,0U}};
    std::memcpy(bytes.data()+pos,&value,sizeof(value));
    std::copy(name.begin(),name.end(),bytes.end()-6);
    const View view(bytes);
    const std::optional<Weight> hit=view.lookup(name);
    check(hit && (*hit).incoming==5U && (*hit).work==12U,"lost summary");
    check(!view.lookup("Symbol"),"case-dependent lookup");
    bytes.back()='x';
    check(!view.lookup(name),"stored spelling differs");
    value.offset=std::numeric_limits<Cost>::max();
    std::memcpy(bytes.data()+pos,&value,sizeof(value));
    check(!view.lookup(name),"invalid offset");
}
} // namespace

int main() {
    try {
        depths();
        recursive_group();
        density();
        weights();
        dictionary();
        std::puts("chain, SCC, repeated calls, saturation and exact names checked");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr,"%s\n",e.what());
        return 1;
    }
}
