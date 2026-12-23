#include "bounds.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace stx_boot {
namespace {
constexpr Cost most=std::numeric_limits<Cost>::max();

[[nodiscard]] Cost sum(const Cost a,const Cost b) noexcept {
    const Cost total=a>most-b?most:a+b;
    return total;
}

[[nodiscard]] std::optional<Cost> sum(const std::optional<Cost> a,const std::optional<Cost> b) noexcept {
    if (!a || !b || *a>most-*b) return std::nullopt;
    return *a+*b;
}

[[nodiscard]] std::optional<Cost> larger(const std::optional<Cost> a,const std::optional<Cost> b) noexcept {
    if (!a || !b) return std::nullopt;
    return std::max(*a,*b);
}

struct Rest {
    Bound cost{};
    bool returns{};
};
} // namespace

Index narrowed(const Cost cost) noexcept {
    const Index value=static_cast<Index>(std::min<Cost>(cost,longest_service));
    return value;
}

Index ranked(const Bound& cost) noexcept { return narrowed(cost.upper.value_or(cost.lower)); }

Bound at_least(const Cost lower) noexcept { return Bound{lower,std::nullopt}; }
Bound exactly(const Cost cost) noexcept { return Bound{cost,cost}; }

Bound across_drain(const Bound& first,const Bound& second) noexcept {
    return Bound{sum(first.lower,second.lower),sum(first.upper,second.upper)};
}

Bound wait_for_both(const Bound& left,const Bound& right) noexcept {
    return Bound{std::max(left.lower,right.lower),larger(left.upper,right.upper)};
}

Bound either_path(const Bound& left,const Bound& right) noexcept {
    return Bound{std::min(left.lower,right.lower),larger(left.upper,right.upper)};
}

Bound traverse(const Network& network,const std::span<const Passage> blocks,const Cost width) {
    if (blocks.empty() || !width) throw std::invalid_argument("function without blocks");
    // What is left from the start of each block to a return. Components
    // are numbered forward, so everything behind a block is done first.
    std::vector<Rest> rest(blocks.size());
    for (Index k=network.size();k!=0U;--k) {
        const Index id=k-1U;
        const std::span<const Unit> group=network.members(id);
        bool repeats=group.size()>1U;
        Rest onward{};
        for (const Unit node : group) {
            if (blocks[node.id].returns) {
                onward.cost=onward.returns?either_path(onward.cost,Bound{}):Bound{};
                onward.returns=true;
            }
            for (const Unit to : network.children(node)) {
                if (network.component(to)==id) {
                    repeats=true;
                    continue;
                }
                const Rest& next=rest[to.id];
                if (!next.returns) continue;
                onward.cost=onward.returns?either_path(onward.cost,next.cost):next.cost;
                onward.returns=true;
            }
        }
        for (const Unit node : group) {
            // Every way through a ring visits at least the block it enters.
            Rest& here=rest[node.id];
            here.returns=onward.returns;
            here.cost.lower=sum(blocks[node.id].slots,onward.cost.lower);
            here.cost.upper=repeats?std::nullopt:sum(blocks[node.id].upper,onward.cost.upper);
        }
    }
    const Rest& whole=rest.front();
    if (!whole.returns) return at_least(blocks.front().slots/width);
    // Rounded down: the caller may use what is left of the last tick.
    return Bound{whole.cost.lower/width,whole.cost.upper};
}
} // namespace stx_boot
