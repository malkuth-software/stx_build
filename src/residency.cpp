#include <stx_priroda/residency.hpp>
#include <algorithm>
#include <cassert>
#include <limits>
#include <stdexcept>

namespace stx_priroda::dispatch {
namespace {
[[nodiscard]] Count added(const Count count,const std::int32_t change) noexcept {
    const std::int64_t total=static_cast<std::int64_t>(count)+change;
    assert(total>=0 && total<=std::numeric_limits<Count>::max());
    return static_cast<Count>(total);
}

void carry(Tick& sum,const Count count,const Tick elapsed) noexcept {
    constexpr Tick limit=std::numeric_limits<Tick>::max();
    if (count && elapsed>(limit-sum)/count) sum=limit;
    else sum+=elapsed*count;
}
} // namespace

void Residency::reset(const Architecture arch,const Count sites,const Count operands,
                      const Pressure through) {
    if (!sites || sites>maximum_sites || operands>maximum_operands ||
        through.integer>maximum_sites || through.vector>maximum_sites ||
        through.unresolved>maximum_sites) throw std::invalid_argument("residency shape");
    const Budget limits=budget(arch);
    values_.reserve(operands);
    inputs_.reserve(operands);
    changes_.assign(sites,Change{});
    values_.clear();
    inputs_.clear();
    capacity_=operands;
    outside_=sites;
    budget_=limits;
    active_=through;
    peak_=through;
    prior_=Dates{};
    cost_=Holding{};
}

Version Residency::incoming(const Bank bank) {
    return define(Site{outside_},bank);
}

Version Residency::define(const Site producer,const Bank bank) {
    if (producer.index>outside_ || values_.size()>=capacity_)
        throw std::invalid_argument("residency definition");
    const Version value{static_cast<Count>(values_.size())};
    values_.push_back(Readers{bank,producer.index,0U,0U,outside_});
    return value;
}

void Residency::read(const Site consumer,const Version value) {
    if (consumer.index>=outside_ || value.index>=values_.size())
        throw std::invalid_argument("residency use");
    Readers& readers=values_[value.index];
    if (readers.last==consumer.index) return;
    if (inputs_.size()>=capacity_) throw std::invalid_argument("residency capacity");
    Change& change=changes_[consumer.index];
    if (change.end==0U) change.first=static_cast<Count>(inputs_.size());
    else if (change.end!=inputs_.size()) throw std::invalid_argument("noncontiguous reads");
    inputs_.push_back(value);
    change.end=static_cast<Count>(inputs_.size());
    readers.last=consumer.index;
    ++readers.count;
    readers.parity^=consumer.index;
}

void Residency::retain(const Version value) {
    if (value.index>=values_.size()) throw std::invalid_argument("residency export");
    Readers& readers=values_[value.index];
    ++readers.count;
    readers.parity^=outside_;
}

void Residency::credit(const Readers& readers) noexcept {
    // XOR of the remaining reader IDs is the last ID at cardinality
    // one. There is no mask-width limit and no scan for that consumer.
    if (readers.count!=1U || readers.parity==outside_) return;
    Change& last=changes_[readers.parity];
    last.integer-=static_cast<std::int32_t>(readers.bank==Bank::integer);
    last.vector-=static_cast<std::int32_t>(readers.bank==Bank::vector);
    last.unknown-=static_cast<std::int32_t>(readers.bank==Bank::unknown);
}

void Residency::start() noexcept {
    for (const Readers& readers : values_) {
        if (!readers.count) continue;
        if (readers.producer==outside_) {
            active_.integer+=static_cast<Count>(readers.bank==Bank::integer);
            active_.vector+=static_cast<Count>(readers.bank==Bank::vector);
            active_.unresolved+=static_cast<Count>(readers.bank==Bank::unknown);
        } else {
            Change& birth=changes_[readers.producer];
            birth.integer+=static_cast<std::int32_t>(readers.bank==Bank::integer);
            birth.vector+=static_cast<std::int32_t>(readers.bank==Bank::vector);
            birth.unknown+=static_cast<std::int32_t>(readers.bank==Bank::unknown);
        }
        credit(readers);
    }
    peak_=active_;
}

bool Residency::opens_excess(const Site site) const noexcept {
    const Change& delta=changes_[site.index];
    const Count integers=active_.integer+static_cast<Count>(std::max(delta.integer,0));
    const Count vectors=active_.vector+static_cast<Count>(std::max(delta.vector,0));
    const bool more_i=integers>std::max(active_.integer,budget_.integer_values);
    const bool more_v=vectors>std::max(active_.vector,budget_.vector_values);
    return more_i || more_v;
}

void Residency::issue(const Site site,const Dates launch) noexcept {
    assert(launch.minimum>=prior_.minimum && launch.padded>=prior_.padded);
    const Tick quick=launch.minimum-prior_.minimum;
    const Tick extended=launch.padded-prior_.padded;
    carry(cost_.integer.minimum,active_.integer,quick);
    carry(cost_.integer.padded,active_.integer,extended);
    carry(cost_.vector.minimum,active_.vector,quick);
    carry(cost_.vector.padded,active_.vector,extended);
    prior_=launch;
    const Change& delta=changes_[site.index];
    active_.integer=added(active_.integer,delta.integer);
    active_.vector=added(active_.vector,delta.vector);
    active_.unresolved=added(active_.unresolved,delta.unknown);
    peak_.integer=std::max(peak_.integer,active_.integer);
    peak_.vector=std::max(peak_.vector,active_.vector);
    peak_.unresolved=std::max(peak_.unresolved,active_.unresolved);
    for (Count k=delta.first;k<delta.end;++k) {
        Readers& readers=values_[inputs_[k].index];
        --readers.count;
        readers.parity^=site.index;
        credit(readers);
    }
}
} // namespace stx_priroda::dispatch
