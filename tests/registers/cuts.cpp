// The third version's cuts against every labelling, on small random values:
// each value's least cut under a run of prices that rise and fall, on one
// graph warm-started from price to price, must cost what the cheapest
// labelling costs. This is the class of fault a warm start or a maximum
// flow can have: a cut that is not the least, or a cost that drifts.
//
// Build and run on the M4 (never on the laptop):
//   clang++ -std=c++20 -O1 -I scheduler/llvm tests/registers/cuts.cpp \
//       scheduler/llvm/budget.cpp -o cuts && ./cuts
#include "budget.hpp"
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using stx_budget::Change;
using stx_budget::Cost;
using stx_budget::Place;
using stx_budget::Value;
using stx_budget::infinite;

// A small generator with a fixed seed: the same cases on every run.
struct Random {
    std::uint64_t state{};
    [[nodiscard]] std::uint32_t next() {
        state=state*6364136223846793005ULL+1442695040888963407ULL;
        return static_cast<std::uint32_t>(state>>33U);
    }
    [[nodiscard]] std::uint32_t below(const std::uint32_t n) { return n==0U?0U:next()%n; }
};

// The cost of one labelling, by the rules the graph encodes; infinite if
// it breaks one.
[[nodiscard]] Cost labelling_cost(const Value& value,const std::vector<Cost>& prices,const std::vector<std::uint8_t>& reg,
                                  const std::vector<std::uint8_t>& inv) {
    Cost total=0;
    for (std::size_t e=0U;e<value.places.size();++e) {
        const Place& place=value.places[e];
        // A recomputable value's definition may be left out; kept, it costs
        // its visits, and the value is counted from minus that.
        const bool droppable=value.remat && place.def && !place.use && place.drop>0 && place.fixed_register!=1;
        if (droppable && !reg[e]) total-=place.drop;
        const bool must=place.use || (place.def && !droppable) || place.fixed_register==1;
        if (must && !reg[e]) return infinite;
        if ((place.fixed_register==0 || place.lowered) && reg[e]) return infinite;
        if ((place.def || place.fixed_invalid==1) && !inv[e]) return infinite;
        if (place.fixed_invalid==0 && inv[e]) return infinite;
        if (!value.remat && !reg[e] && inv[e]) return infinite;
        if (reg[e]) total+=prices[e];
    }
    for (const Change& change : value.changes) {
        const std::uint32_t a=change.from;
        const std::uint32_t b=change.to;
        if (change.frozen) {
            if (reg[a]!=reg[b] || inv[a]!=inv[b]) return infinite;
            continue;
        }
        if (!reg[a] && reg[b]) total+=change.raise;
        if (!inv[b] && inv[a]) total+=change.store;
        if (!change.into_def && !inv[a] && inv[b]) return infinite;
    }
    return total;
}

[[nodiscard]] Cost cheapest(const Value& value,const std::vector<Cost>& prices) {
    const std::uint32_t places=static_cast<std::uint32_t>(value.places.size());
    const std::uint32_t bits=2U*places;
    Cost best=infinite;
    std::vector<std::uint8_t> reg(places,0U);
    std::vector<std::uint8_t> inv(places,0U);
    for (std::uint32_t mask=0U;mask<(1U<<bits);++mask) {
        for (std::uint32_t e=0U;e<places;++e) {
            reg[e]=static_cast<std::uint8_t>((mask>>(2U*e))&1U);
            inv[e]=static_cast<std::uint8_t>((mask>>(2U*e+1U))&1U);
        }
        const Cost cost=labelling_cost(value,prices,reg,inv);
        if (cost<best) best=cost;
    }
    return best;
}

[[nodiscard]] Value random_value(Random& random) {
    Value value{};
    const std::uint32_t places=1U+random.below(6U);
    value.remat=random.below(4U)==0U;
    for (std::uint32_t e=0U;e<places;++e) {
        Place place{};
        const std::uint32_t kind=random.below(10U);
        place.use=kind==0U;
        place.def=(kind==1U && e==0U) || (kind==5U && random.below(3U)==0U);
        if (kind==2U) place.fixed_register=static_cast<std::int8_t>(random.below(2U));
        if (kind==3U) place.fixed_invalid=static_cast<std::int8_t>(random.below(2U));
        place.lowered=kind==4U;
        if (place.def && random.below(2U)==0U) place.drop=static_cast<Cost>(1U+random.below(400U));
        value.places.push_back(place);
    }
    // A line of changes, and a few more between any two places.
    for (std::uint32_t e=0U;e+1U<places;++e) {
        Change change{};
        change.from=e;
        change.to=e+1U;
        change.raise=static_cast<Cost>(random.below(300U));
        change.store=static_cast<Cost>(random.below(300U));
        change.frozen=random.below(12U)==0U;
        change.into_def=random.below(8U)==0U;
        value.changes.push_back(change);
    }
    const std::uint32_t extra=random.below(3U);
    for (std::uint32_t k=0U;k<extra && places>1U;++k) {
        Change change{};
        change.from=random.below(places);
        change.to=random.below(places);
        if (change.from==change.to) continue;
        change.raise=static_cast<Cost>(random.below(300U));
        change.store=static_cast<Cost>(random.below(300U));
        value.changes.push_back(change);
    }
    return value;
}
} // namespace

int main() {
    Random random{};
    random.state=20261223U;
    unsigned wrong=0U;
    unsigned cases=0U;
    unsigned feasible=0U;
    for (unsigned c=0U;c<20000U;++c) {
        const Value value=random_value(random);
        std::vector<std::vector<Cost>> prices{};
        const unsigned steps=1U+random.below(8U);
        std::vector<Cost> step(value.places.size(),0);
        for (unsigned s=0U;s<steps;++s) {
            // Prices rise and fall, at times to zero.
            for (Cost& price : step) {
                const std::uint32_t move=random.below(4U);
                if (move==0U) price=0;
                else if (move==1U) price=static_cast<Cost>(random.below(1000U));
                else if (move==2U) price=price/2;
            }
            prices.push_back(step);
        }
        const std::vector<Cost> found=stx_budget::least_cuts(value,prices);
        for (unsigned s=0U;s<steps;++s) {
            ++cases;
            const Cost expected=cheapest(value,prices[s]);
            if (expected<infinite) ++feasible;
            const Cost got=found[s]>=infinite?infinite:found[s];
            if (got==expected) continue;
            ++wrong;
            if (wrong<=10U)
                std::printf("case %u step %u: cut %lld, cheapest %lld\n",c,s,static_cast<long long>(got),
                            static_cast<long long>(expected));
        }
    }
    std::printf("cuts: %u cases (%u feasible), %u wrong\n",cases,feasible,wrong);
    return wrong==0U?0:1;
}
