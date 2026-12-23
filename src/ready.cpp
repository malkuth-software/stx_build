#include <stx_priroda/ready.hpp>
#include <algorithm>
#include <stdexcept>

namespace stx_priroda::dispatch {
namespace {
[[nodiscard]] Tick ticks_for(const Tick work,const Count width) noexcept {
    const Tick ticks=(work+width-1U)/width;
    return ticks;
}
} // namespace

Ready::Ready(const Architecture architecture,const std::span<ReadyRow> rows) :
    budget_(budget(architecture)),rows_(rows) {
    if (rows.empty() || rows.size()>maximum_sites) throw std::invalid_argument("ready region size");
    for (const ReadyRow& row : rows) {
        if (!row.service.minimum || row.service.lane>Lane::product)
            throw std::invalid_argument("invalid service");
    }
    // At most maximum_sites steps, each with two 32-bit charges.
    // The resulting dates and aggregate resource bounds fit in Tick.
    Tick reads=0U;
    Tick products=0U;
    for (ReadyRow& row : rows) {
        const Service& s=row.service;
        row.available=Dates{};
        row.tail.minimum=s.minimum;
        row.tail.padded=Tick{s.minimum}+s.padding+s.demand;
        horizon_=std::max(horizon_,row.tail.minimum);
        reads+=static_cast<Count>(s.lane==Lane::memory);
        products+=static_cast<Count>(s.lane==Lane::product);
    }
    const Tick launches=ticks_for(rows.size(),budget_.issue);
    const Tick memory=ticks_for(reads,budget_.memory);
    horizon_=std::max(horizon_,std::max(launches,std::max(memory,products)));
    initial_=horizon_;
}
} // namespace stx_priroda::dispatch
