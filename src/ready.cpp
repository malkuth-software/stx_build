#include <stx_priroda/ready.hpp>
#include <algorithm>
#include <stdexcept>

namespace stx_priroda::dispatch {
namespace {
[[nodiscard]] Tick difference(const Tick end,const Tick begin) noexcept {
    const Tick elapsed=std::max(end,begin)-begin;
    return elapsed;
}

[[nodiscard]] Tick ticks_for(const Tick work,const Count width) noexcept {
    const Tick ticks=(work+width-1U)/width;
    return ticks;
}
} // namespace

bool Priority::before(const Priority& other) const noexcept {
    // Storage and transport hints cost at most the available slack.
    // An exact tie keeps incoming order even if the queue is reversed.
    if (launch!=other.launch) return launch<other.launch;
    if (continues_group!=other.continues_group) return continues_group;
    if (protected_launch!=other.protected_launch) return protected_launch<other.protected_launch;
    if (remaining!=other.remaining) return remaining>other.remaining;
    return site.index<other.site.index;
}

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
}

void Ready::follow(const Site producer,const Site consumer) noexcept {
    ReadyRow& source=rows_[producer.index];
    const Dates next=rows_[consumer.index].tail;
    const Service& cost=source.service;
    source.tail.minimum=std::max(source.tail.minimum,next.minimum+cost.minimum);
    source.tail.padded=std::max(source.tail.padded,next.padded+cost.minimum+cost.padding);
    horizon_=std::max(horizon_,source.tail.minimum);
}

Tick Ready::start(const Cursor& cursor,const Lane lane,const Tick ready) const noexcept {
    const bool memory=(lane==Lane::memory) & (cursor.memory==budget_.memory);
    const bool product=(lane==Lane::product) & (cursor.products!=0U);
    const bool full=(cursor.issued==budget_.issue) | memory | product;
    const Tick slot=cursor.now+static_cast<Tick>(full);
    const Tick result=std::max(slot,ready);
    return result;
}

Priority Ready::price(const Candidate candidate) const noexcept {
    const ReadyRow& row=rows_[candidate.site.index];
    const Lane lane=row.service.lane;
    const Tick early=start(minimum_,lane,row.available.minimum);
    const Tick late=start(padded_,lane,row.available.padded);
    // Count only delay that is still in front of this specific consumer.
    // A past stall that shifted the whole clock is already paid.
    const Tick exposed=difference(late-padded_.now,early-minimum_.now);
    const Tick slack=difference(horizon_,early+row.tail.minimum);
    const Tick exposure=exposed+static_cast<Tick>(candidate.raises_excess);
    const Tick wait=std::min(slack,exposure);
    const Tick tail=std::min(row.tail.padded,row.tail.minimum+slack);
    const Priority result{early,early+wait,tail,candidate.site,candidate.raises_excess,
                          candidate.continues_group};
    return result;
}

void Ready::advance(Cursor& cursor,const Lane lane,const Tick at) noexcept {
    const Count same=static_cast<Count>(at==cursor.now);
    cursor.issued=cursor.issued*same+1U;
    cursor.memory=cursor.memory*same+static_cast<Count>(lane==Lane::memory);
    cursor.products=cursor.products*same+static_cast<Count>(lane==Lane::product);
    cursor.now=at;
}

Dates Ready::issue(const Site site) noexcept {
    const ReadyRow& row=rows_[site.index];
    const Service& cost=row.service;
    const Tick early=start(minimum_,cost.lane,row.available.minimum);
    const Tick late=start(padded_,cost.lane,row.available.padded);
    advance(minimum_,cost.lane,early);
    advance(padded_,cost.lane,late);
    const Dates done{early+cost.minimum,late+cost.minimum+cost.padding};
    finish_.minimum=std::max(finish_.minimum,done.minimum);
    finish_.padded=std::max(finish_.padded,done.padded);
    horizon_=std::max(horizon_,early+row.tail.minimum);
    return done;
}

void Ready::release(const Site consumer,const Dates completion) noexcept {
    Dates& ready=rows_[consumer.index].available;
    ready.minimum=std::max(ready.minimum,completion.minimum);
    ready.padded=std::max(ready.padded,completion.padded);
}
} // namespace stx_priroda::dispatch
