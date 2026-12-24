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

namespace {
[[nodiscard]] Count beyond(const Count live,const Count limit) noexcept {
    const Count over=std::max(live,limit)-limit;
    return over;
}
} // namespace

bool fits(const Pressure peak,const Budget limits) noexcept {
    const bool result=peak.integer<=limits.integer_values && peak.vector<=limits.vector_values;
    return result;
}

Tick excess(const Pressure peak,const Budget limits) noexcept {
    const Tick total=Tick{beyond(peak.integer,limits.integer_values)}+beyond(peak.vector,limits.vector_values);
    return total;
}

bool on_line(const Budget limits) noexcept {
    const bool sequential=limits.issue==1U;
    return sequential;
}

Claim charged(const Claim& claim,const Budget limits) {
    // Two banks of at most 2^32 values each, so neither product can wrap.
    const Tick values=excess(claim.peak,limits);
    const Tick least=values*eviction_lower;
    const Tick most=values*eviction_upper;
    const Tick lower=added(claim.time.lower(),least);
    const Tick stretch=added(claim.stretch,most);
    const std::optional<Tick> upper=claim.time.upper();
    if (!upper) return Claim{Bound::at_least(lower),claim.peak,stretch};
    const Tick highest=added(*upper,most);
    return Claim{Bound::within(lower,highest-lower),claim.peak,stretch};
}

namespace {
// Whether a time rose, on either clock, or under the stated long delay
// when neither has an upper cost.
[[nodiscard]] bool later(const Claim& before,const Claim& after) noexcept {
    if (after.time.lower()>before.time.lower()) return true;
    const std::optional<Tick> was=before.time.upper();
    const std::optional<Tick> is=after.time.upper();
    if (was && !is) return true;
    if (was && is) return *is>*was;
    const bool longer=!was && !is && after.stretch>before.stretch;
    return longer;
}

[[nodiscard]] bool earlier(const Claim& before,const Claim& after) noexcept {
    if (after.time.lower()<before.time.lower()) return true;
    const std::optional<Tick> was=before.time.upper();
    const std::optional<Tick> is=after.time.upper();
    const bool result=is && (!was || *is<*was);
    return result;
}

// A lower peak that no bank paid for.
[[nodiscard]] bool fewer(const Pressure old,const Pressure now) noexcept {
    const bool result=now.integer<=old.integer && now.vector<=old.vector &&
                      (now.integer<old.integer || now.vector<old.vector);
    return result;
}

// The reading of rule 2 the published evidence was made under.
[[nodiscard]] bool worsens_by_fit(const Claim& before,const Claim& after,const Budget limits) noexcept {
    const Pressure& old=before.peak;
    const Pressure& now=after.peak;
    if (fits(now,limits) && !fits(old,limits)) return false;
    if (beyond(now.integer,limits.integer_values)>beyond(old.integer,limits.integer_values) ||
        beyond(now.vector,limits.vector_values)>beyond(old.vector,limits.vector_values)) return true;
    return later(before,after);
}

[[nodiscard]] bool improves_by_fit(const Claim& before,const Claim& after,const Budget limits) noexcept {
    if (excess(after.peak,limits)<excess(before.peak,limits)) return true;
    const bool result=earlier(before,after) || fewer(before.peak,after.peak);
    return result;
}
} // namespace

bool worsens(const Claim& before,const Claim& after,const Budget limits) {
    if (after.peak.unresolved>before.peak.unresolved) return true;
    if (!on_line(limits)) return worsens_by_fit(before,after,limits);
    // A time that ignores missing registers is not a real time.
    const bool result=later(charged(before,limits),charged(after,limits));
    return result;
}

bool improves(const Claim& before,const Claim& after,const Budget limits) {
    if (worsens(before,after,limits)) return false;
    if (!on_line(limits)) return improves_by_fit(before,after,limits);
    const bool result=earlier(charged(before,limits),charged(after,limits)) || fewer(before.peak,after.peak);
    return result;
}
} // namespace stx_priroda
