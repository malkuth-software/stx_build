#include <stx_priroda/bound.hpp>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace stx_priroda {
namespace {
constexpr Tick ceiling=std::numeric_limits<Tick>::max();

[[nodiscard]] Tick added(const Tick a,const Tick b) {
    if (a>ceiling-b) throw std::overflow_error("bound sum");
    const Tick sum=a+b;
    return sum;
}

[[nodiscard]] Tick multiplied(const Tick cost,const Count times) {
    if (times && cost>ceiling/times) throw std::overflow_error("bound product");
    const Tick product=cost*times;
    return product;
}
} // namespace

Visits Visits::exactly(const Count number) noexcept { return Visits(number,number); }

Visits Visits::between(const Count least,const Count greatest) {
    if (least>greatest) throw std::invalid_argument("visit range");
    return Visits(least,greatest);
}

Bound Bound::exact(const Tick cost) noexcept { return Bound(cost,Tick{0U}); }

Bound Bound::within(const Tick lower,const Tick above) {
    const Tick highest=added(lower,above);
    return Bound(lower,highest-lower);
}

Bound Bound::at_least(const Tick lower) noexcept { return Bound(lower,std::nullopt); }

std::optional<Tick> Bound::upper() const noexcept {
    if (!above_) return std::nullopt;
    const Tick highest=lower_+*above_;
    return highest;
}

Bound across_drain(const Bound first,const Bound second) {
    const Tick lower=added(first.lower(),second.lower());
    const std::optional<Tick> a=first.upper();
    const std::optional<Tick> b=second.upper();
    if (!a || !b) return Bound::at_least(lower);
    const Tick highest=added(*a,*b);
    return Bound::within(lower,highest-lower);
}

Bound overlapping(const Bound first,const Bound second,const Tick path) {
    if (path>added(first.lower(),second.lower())) throw std::invalid_argument("dependent path");
    const Tick lower=std::max(path,std::max(first.lower(),second.lower()));
    const std::optional<Tick> a=first.upper();
    const std::optional<Tick> b=second.upper();
    if (!a || !b) return Bound::at_least(lower);
    const Tick highest=added(*a,*b);
    return Bound::within(lower,highest-lower);
}

namespace {
// Every caller's lower is at most one of the two lower costs, and each
// upper is at least its own lower, so the difference cannot wrap.
[[nodiscard]] Bound larger_upper(const Tick lower,const Bound left,const Bound right) noexcept {
    const std::optional<Tick> a=left.upper();
    const std::optional<Tick> b=right.upper();
    if (!a || !b) return Bound::at_least(lower);
    const Tick highest=std::max(*a,*b);
    return Bound::within(lower,highest-lower);
}
} // namespace

Bound wait_for_both(const Bound left,const Bound right) noexcept {
    return larger_upper(std::max(left.lower(),right.lower()),left,right);
}

Bound either_path(const Bound left,const Bound right) noexcept {
    return larger_upper(std::min(left.lower(),right.lower()),left,right);
}

Bound repeat(const Bound piece,const Visits visits) {
    const Tick lower=multiplied(piece.lower(),visits.least());
    // A piece that never runs costs nothing, however long it might take.
    if (!visits.greatest()) return Bound::exact(0U);
    const std::optional<Tick> once=piece.upper();
    if (!once) return Bound::at_least(lower);
    const Tick highest=multiplied(*once,visits.greatest());
    return Bound::within(lower,highest-lower);
}

bool improves(const Claim& before,const Claim& after,const Budget limits) noexcept {
    const Pressure& old=before.peak;
    const Pressure& now=after.peak;
    if (now.unresolved || now.integer>limits.integer_values || now.vector>limits.vector_values) return false;
    if (now.integer>old.integer || now.vector>old.vector) return false;
    if (after.time.lower()>before.time.lower()) return false;
    const std::optional<Tick> was=before.time.upper();
    const std::optional<Tick> is=after.time.upper();
    if (was && !is) return false;
    if (was && is && *is>*was) return false;
    const bool ceiling_falls=is && (!was || *is<*was);
    const bool better=ceiling_falls || after.time.lower()<before.time.lower() ||
                      now.integer<old.integer || now.vector<old.vector;
    return better;
}
} // namespace stx_priroda
