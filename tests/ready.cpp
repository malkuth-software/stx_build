#include <stx_priroda/residency.hpp>
#include <array>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace stx_priroda;
using namespace stx_priroda::dispatch;

void check(const bool ok,const char* message) {
    if (!ok) throw std::logic_error(message);
}

void check_machine(const Architecture arch) {
    std::array<ReadyRow,7> rows{};
    rows[0].service=Service{Lane::memory,4,1,0};
    rows[1].service=rows[0].service;
    rows[2].service=Service{Lane::product,12,0,0};
    rows[3].service=Service{Lane::ordinary,1,0,0};
    rows[4].service=rows[3].service;
    rows[5].service=Service{Lane::ordinary,1,0,1};
    rows[6].service=Service{Lane::memory,4,0,0};
    Ready ready(arch,rows);
    ready.follow(Site{0},Site{3});
    ready.follow(Site{1},Site{4});
    const Candidate a{Site{0}};
    const Candidate b{Site{1}};
    check(ready.price(a).before(ready.price(b)),"uncertain tie stable");
    check(!ready.price(b).before(ready.price(a)),"queue order leaked");
    check(ready.price(Candidate{Site{5}}).before(ready.price(Candidate{Site{4}})),
          "predicate does not propagate");
    check(ready.price(Candidate{Site{6}}).before(ready.price(Candidate{Site{0},true})),
          "unnecessary pressure");
    check(ready.price(Candidate{Site{1},false,true}).before(ready.price(a)),"adjacency");
    const Dates load=ready.issue(a.site);
    ready.release(Site{3},load);
    check(load.minimum==4U && load.padded==5U,"padded read");
    const Dates second=ready.issue(b.site);
    check(second.minimum==(arch==Architecture::arm64?5U:4U),"memory budget");
    ready.release(Site{4},second);
    check(ready.price(Candidate{Site{2}}).before(ready.price(Candidate{Site{3}})),
          "unnecessary wait");
    check(ready.floor()==12U,"floor");
}

void holding(const Architecture arch) {
    const Budget limit=budget(arch);
    for (Count first=0U;first<2U;++first) {
        Residency ledger{};
        ledger.reset(arch,3U,8U,Pressure{limit.integer_values-1U,limit.vector_values,0U});
        const Version shared=ledger.incoming(Bank::integer);
        ledger.read(Site{0},shared);
        ledger.read(Site{0},shared);
        const Version one=ledger.define(Site{0},Bank::integer);
        ledger.read(Site{1},shared);
        const Version two=ledger.define(Site{1},Bank::integer);
        ledger.read(Site{2},one);
        ledger.read(Site{2},two);
        const Version out=ledger.define(Site{2},Bank::vector);
        ledger.retain(out);
        ledger.start();
        const Site a{first};
        const Site b{1U-first};
        check(ledger.opens_excess(a) && ledger.opens_excess(b),"early last-use credit");
        ledger.issue(a,Dates{0,0});
        check(!ledger.opens_excess(b),"missing last-use credit");
        check(ledger.opens_excess(Site{2}),"wrong pressure bank");
        ledger.issue(b,Dates{1,2});
        ledger.issue(Site{2},Dates{3,6});
        check(ledger.live().integer==limit.integer_values-1U,"retained local value");
        check(ledger.live().vector==limit.vector_values+1U,"lost export");
        const Holding cost=ledger.cost();
        check(cost.integer.minimum==(limit.integer_values+1U)*3U,"fast holding time");
        check(cost.integer.padded==cost.integer.minimum*2U,"padded holding time");
    }
}

void independent() {
    std::array<ReadyRow,5> rows{};
    rows[0].service=Service{Lane::memory,4,1,0};
    rows[1].service=Service{Lane::memory,4,0,0};
    rows[2].service=Service{Lane::product,12,0,0};
    Ready ready(Architecture::x86_64,rows);
    ready.follow(Site{0},Site{3});
    ready.follow(Site{1},Site{4});
    check(ready.price(Candidate{Site{0}}).before(ready.price(Candidate{Site{1}})),
          "forgot transfer exposure");
    const Dates load=ready.issue(Site{0});
    const Dates exact=ready.issue(Site{1});
    ready.release(Site{3},load);
    ready.release(Site{4},exact);
    const Priority use=ready.price(Candidate{Site{3}});
    const Priority fill=ready.price(Candidate{Site{4}});
    check(use.launch==fill.launch && fill.before(use),"lost independent work");
    const Dates done=ready.issue(Site{3});
    check(done.minimum==5U && done.padded==6U,"padding changed minimum");

    std::array<ReadyRow,2> chain{};
    chain[0].service=rows[0].service;
    Ready fixed(Architecture::arm64,chain);
    fixed.follow(Site{0},Site{1});
    const Dates read=fixed.issue(Site{0});
    fixed.release(Site{1},read);
    const Priority only=fixed.price(Candidate{Site{1}});
    check(only.launch==only.protected_launch,"charged padding on a critical chain");
}
} // namespace

int main() {
    try {
        check_machine(Architecture::arm64);
        check_machine(Architecture::x86_64);
        independent();
        holding(Architecture::arm64);
        holding(Architecture::x86_64);
        std::puts("live source ties, pressure, launch slots, predicates, padding and slack checked");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
