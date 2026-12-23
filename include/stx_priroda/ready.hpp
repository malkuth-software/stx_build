#pragma once
#include "encoder.hpp"
#include <algorithm>
#include <span>

namespace stx_priroda::dispatch {

// LLVM owns the graph, candidate set and target checks. The client stores
// one row per incoming instruction. The two dates follow the same choices.
enum class Lane : std::uint8_t { ordinary, memory, product };
struct Service {
    Lane lane{};
    Count minimum{1U};
    Count padding{};
    Count demand{};
};

struct Dates {
    Tick minimum{};
    Tick padded{};
};

struct ReadyRow {
    Service service{};
    Dates available{};
    Dates tail{};
};

struct Candidate {
    Site site{};
    bool raises_excess{};
    bool continues_group{};
};

struct Priority {
    Tick launch{};
    Tick protected_launch{};
    Tick remaining{};
    Site site{};
    bool raises_excess{};
    bool continues_group{};

    [[nodiscard]] bool before(const Priority& other) const noexcept;
};

// The client initializes service and incoming dates, then walks the
// value and memory edges once in reverse dependency order. No graph
// or instruction is copied. All storage must outlive the cursor.
class Ready final {
public:
    Ready(Architecture architecture,std::span<ReadyRow> rows);
    void follow(Site producer,Site consumer) noexcept;
    // Back to the first tick for another order of the same region. The
    // remaining paths are kept, since they do not depend on the order.
    // Call it only after every edge has been followed.
    void restart() noexcept;
    [[nodiscard]] Priority price(Candidate candidate) const noexcept;
    [[nodiscard]] Dates issue(Site site) noexcept;
    // Issues a site inside the instruction issued last, as when two
    // accesses become one paired access. It takes no slot of its own: it
    // starts with that instruction, or later if it is not ready yet.
    [[nodiscard]] Dates join(Site site) noexcept;
    void release(Site consumer,Dates completion) noexcept;
    [[nodiscard]] Dates launched() const noexcept { return Dates{minimum_.now,padded_.now}; }
    [[nodiscard]] Dates finish() const noexcept { return finish_; }
    [[nodiscard]] Tick floor() const noexcept { return horizon_; }
private:
    struct Cursor {
        Tick now{};
        Count issued{};
        Count memory{};
        Count products{};
    };

    [[nodiscard]] Tick start(const Cursor& cursor,Lane lane,Tick ready) const noexcept;
    static void advance(Cursor& cursor,Lane lane,Tick at) noexcept;
    const Budget budget_;
    std::span<ReadyRow> rows_;
    Cursor minimum_{};
    Cursor padded_{};
    Dates finish_{};
    Tick horizon_{};
    Tick initial_{};
};
namespace detail {
[[nodiscard]] inline Tick difference(const Tick end,const Tick begin) noexcept {
    const Tick elapsed=std::max(end,begin)-begin;
    return elapsed;
}
} // namespace detail

// Defined here because each is a few operations inside a scheduler's loop.
inline bool Priority::before(const Priority& other) const noexcept {
    // Storage and transport hints cost at most the available slack.
    // An exact tie keeps incoming order even if the queue is reversed.
    if (launch!=other.launch) return launch<other.launch;
    if (continues_group!=other.continues_group) return continues_group;
    if (protected_launch!=other.protected_launch) return protected_launch<other.protected_launch;
    if (remaining!=other.remaining) return remaining>other.remaining;
    return site.index<other.site.index;
}

inline void Ready::follow(const Site producer,const Site consumer) noexcept {
    ReadyRow& source=rows_[producer.index];
    const Dates next=rows_[consumer.index].tail;
    const Service& cost=source.service;
    source.tail.minimum=std::max(source.tail.minimum,next.minimum+cost.minimum);
    source.tail.padded=std::max(source.tail.padded,next.padded+cost.minimum+cost.padding);
    horizon_=std::max(horizon_,source.tail.minimum);
    initial_=horizon_;
}

inline Tick Ready::start(const Cursor& cursor,const Lane lane,const Tick ready) const noexcept {
    const bool memory=(lane==Lane::memory) & (cursor.memory==budget_.memory);
    const bool product=(lane==Lane::product) & (cursor.products!=0U);
    const bool full=(cursor.issued==budget_.issue) | memory | product;
    const Tick slot=cursor.now+static_cast<Tick>(full);
    const Tick result=std::max(slot,ready);
    return result;
}

inline Priority Ready::price(const Candidate candidate) const noexcept {
    const ReadyRow& row=rows_[candidate.site.index];
    const Lane lane=row.service.lane;
    const Tick early=start(minimum_,lane,row.available.minimum);
    const Tick late=start(padded_,lane,row.available.padded);
    // Count only delay that is still in front of this specific consumer.
    // A past stall that shifted the whole clock is already paid.
    const Tick exposed=detail::difference(late-padded_.now,early-minimum_.now);
    const Tick slack=detail::difference(horizon_,early+row.tail.minimum);
    const Tick exposure=exposed+static_cast<Tick>(candidate.raises_excess);
    const Tick wait=std::min(slack,exposure);
    const Tick tail=std::min(row.tail.padded,row.tail.minimum+slack);
    const Priority result{early,early+wait,tail,candidate.site,candidate.raises_excess,
                          candidate.continues_group};
    return result;
}

inline void Ready::advance(Cursor& cursor,const Lane lane,const Tick at) noexcept {
    const Count same=static_cast<Count>(at==cursor.now);
    cursor.issued=cursor.issued*same+1U;
    cursor.memory=cursor.memory*same+static_cast<Count>(lane==Lane::memory);
    cursor.products=cursor.products*same+static_cast<Count>(lane==Lane::product);
    cursor.now=at;
}

inline Dates Ready::issue(const Site site) noexcept {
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

inline Dates Ready::join(const Site site) noexcept {
    const ReadyRow& row=rows_[site.index];
    const Service& cost=row.service;
    const Tick early=std::max(minimum_.now,row.available.minimum);
    const Tick late=std::max(padded_.now,row.available.padded);
    minimum_.now=early;
    padded_.now=late;
    const Dates done{early+cost.minimum,late+cost.minimum+cost.padding};
    finish_.minimum=std::max(finish_.minimum,done.minimum);
    finish_.padded=std::max(finish_.padded,done.padded);
    horizon_=std::max(horizon_,early+row.tail.minimum);
    return done;
}

inline void Ready::release(const Site consumer,const Dates completion) noexcept {
    Dates& ready=rows_[consumer.index].available;
    ready.minimum=std::max(ready.minimum,completion.minimum);
    ready.padded=std::max(ready.padded,completion.padded);
}

inline void Ready::restart() noexcept {
    for (ReadyRow& row : rows_) row.available=Dates{};
    minimum_=Cursor{};
    padded_=Cursor{};
    finish_=Dates{};
    horizon_=initial_;
}
} // namespace stx_priroda::dispatch
