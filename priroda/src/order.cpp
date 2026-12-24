#include <stx_priroda/residency.hpp>
#include <stx_priroda/blocks.hpp>
#include "reserve.hpp"
#include "shelf.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <optional>
#include <stdexcept>
#include <vector>
#include <utility>

namespace stx_priroda::stalls {
namespace {
using dispatch::Candidate;
using dispatch::Priority;
using dispatch::Ready;
using dispatch::ReadyRow;
using dispatch::Residency;
using dispatch::Version;
using detail::Reserve;
using detail::Shelf;
constexpr Count none=std::numeric_limits<Count>::max();
constexpr Tick unlimited=std::numeric_limits<Tick>::max();
constexpr Count deferrals=4U;

// One order of a window with the clock that priced it.
struct Trace {
    std::vector<Count> order{};
    std::vector<Dates> launches{};
    Dates finish{};
    Pressure peak{};
};

// The budget, or in each bank the peak that already exceeds it.
[[nodiscard]] Pressure ceiling(const Pressure peak,const Budget limits) noexcept {
    const Pressure result{std::max(peak.integer,limits.integer_values),
                          std::max(peak.vector,limits.vector_values),0U};
    return result;
}

[[nodiscard]] bool within(const Pressure peak,const Pressure cap) noexcept {
    const bool result=peak.integer<=cap.integer && peak.vector<=cap.vector;
    return result;
}

void count(Pressure& live,const Bank bank,const std::int32_t amount) noexcept {
    // Adding the two's complement of one takes one away.
    const Count change=static_cast<Count>(amount);
    live.integer+=change*static_cast<Count>(bank==Bank::integer);
    live.vector+=change*static_cast<Count>(bank==Bank::vector);
    live.unresolved+=change*static_cast<Count>(bank==Bank::unknown);
}

[[nodiscard]] Claim claim(const Dates finish,const bool bounded,const Pressure peak) {
    if (!bounded) return Claim{Bound::at_least(finish.minimum),peak,finish.padded};
    // Dates count from the start of a window. A late start on the long clock
    // can leave less to wait for inside, so its finish is not always larger.
    const Tick highest=std::max(finish.padded,finish.minimum);
    return Claim{Bound::within(finish.minimum,highest-finish.minimum),peak,finish.padded};
}

// Storage that every pass over a window writes afresh.
struct Scratch {
    std::vector<ReadyRow> rows{};
    // One clock per window. Its remaining paths serve every pass.
    std::optional<Ready> clock{};
    std::vector<Dates> dates{};
    // Described once per window, and the copy one pass issues from.
    Residency described{};
    Residency storage{};
};

void later(Dates& date,const Dates other) noexcept {
    date.minimum=std::max(date.minimum,other.minimum);
    date.padded=std::max(date.padded,other.padded);
}

// The state of one pass over a window: Ready keeps both clocks, Residency
// the exact storage. Issuing a site is the only way to advance either, so
// the finish and peak at the end are a full replay of the order chosen.
class Cursor final {
public:
    Cursor(const Window& window,Scratch& scratch,Trace& trace) :
        window_(window),scratch_(scratch),trace_(trace),ready_(*scratch.clock) {
        const Count n=window.size();
        ready_.restart();
        scratch_.storage=scratch_.described;
        scratch_.dates.assign(window.values(),Dates{});
        for (Count v=n;v<window.values();++v) {
            scratch_.dates[v]=window.arrival(v);
            for (const Reader& reader : window.readers(v))
                ready_.release(Site{reader.site},scratch_.dates[v]);
        }
        trace_.order.clear();
        trace_.launches.clear();
    }
    // Gates and drains depend on the order, not on edges. A date only ever
    // moves later, so telling a site that is not chosen yet is harmless.
    void hold(const Count site) noexcept {
        if (window_.plain()) return;
        ready_.release(Site{site},barrier_);
        if (window_.flow(site)==Flow::drain) ready_.release(Site{site},ready_.finish());
    }
    void issue(const Count site) {
        hold(site);
        const Dates done=ready_.issue(Site{site});
        const Dates launch=ready_.launched();
        scratch_.storage.issue(Site{site},launch);
        scratch_.dates[site]=done;
        if (window_.flow(site)!=Flow::plain) later(barrier_,done);
        for (const Reader& reader : window_.readers(site)) ready_.release(Site{reader.site},done);
        trace_.order.push_back(site);
        trace_.launches.push_back(launch);
    }
    void close() {
        trace_.finish=ready_.finish();
        trace_.peak=scratch_.storage.peak();
    }
    [[nodiscard]] const Ready& clock() const noexcept { return ready_; }
    [[nodiscard]] Dates date(const Count value) const noexcept { return scratch_.dates[value]; }
private:
    const Window& window_;
    Scratch& scratch_;
    Trace& trace_;
    Ready& ready_;
    Dates barrier_{};
};

struct Waiting { Tick date{}; Count block{}; };
struct Later {
    [[nodiscard]] bool operator()(const Waiting a,const Waiting b) const noexcept {
        if (a.date!=b.date) return a.date>b.date;
        return a.block>b.block;
    }
};

// What a parent needs of a block to place it.
struct Node {
    // When it can open and run without waiting on anything outside.
    Dates ready{};
    Count missing{};
    Count deferred{};
    // Base position of its next site.
    Count next{};
    Count shelf{};
};

struct Key { Tick remaining{}; Count site{}; };
struct Sooner {
    [[nodiscard]] bool operator()(const Key a,const Key b) const noexcept {
        if (a.remaining!=b.remaining) return a.remaining>b.remaining;
        return a.site<b.site;
    }
};

[[nodiscard]] Tick past(const Tick end,const Tick begin) noexcept {
    const Tick elapsed=std::max(end,begin)-begin;
    return elapsed;
}

class Solver final {
public:
    Solver(const Window& window,Scratch& scratch) : window_(window),scratch_(scratch) {}

    // Once per indexed window, before any order of it.
    void attach(const std::span<const Count> sequence) {
        describe();
        rank(sequence);
    }

    // Order blocks as nodes. A block opens as a whole, with its storage
    // reserved to the end, and then runs stall by stall. Each wait inside
    // it is open to every other block. One rule makes both choices: the
    // earliest launch, then the least delay still uncovered, then the most
    // work remaining, then incoming order. False, and no trace, if the base
    // sequence itself needs more than the cap. Attach the window first.
    // The most the base sequence of these blocks holds.
    [[nodiscard]] Pressure crest(const Blocks& blocks) {
        fresh_.reset(window_,blocks);
        return fresh_.crest();
    }

    // The next arrange calls order these blocks. The first use of their
    // ledger is prepared once and copied for each.
    void take(const Blocks& blocks) { fresh_.reset(window_,blocks); }
    // The furthest any work that opens storage was ahead of need when the
    // last order looked at it. A lead of at least this much changes nothing.
    [[nodiscard]] Tick ahead() const noexcept { return ahead_; }

    [[nodiscard]] bool arrange(const Blocks& blocks,const Pressure cap,const Tick lead,Trace& trace) {
        if (!fresh_.fits(cap)) return false;
        reserve_=fresh_;
        lead_=lead;
        ahead_=0U;
        const Count m=blocks.size();
        const Count n=window_.size();
        const std::span<const Count> sequence=blocks.sequence();
        Cursor cursor(window_,scratch_,trace);
        for (Shelf& shelf : shelves_) shelf.reset(n);
        stocked_=0U;
        waiting_.clear();
        nodes_.assign(m,Node{});
        for (Count b=0U;b<m;++b) nodes_[b].next=blocks.sites(b).first;
        for (Count i=0U;i<n;++i) {
            const Count b=blocks.owner(i);
            for (const Read& read : window_.reads(i))
                nodes_[b].missing+=static_cast<Count>(read.value<n && blocks.owner(read.value)!=b);
        }
        for (Count b=0U;b<m;++b)
            if (!nodes_[b].missing) arrive(blocks,cursor,b);
        for (Count step=0U;step<n;++step) {
            const Count chosen=choose(blocks,cursor,cap);
            Node& node=nodes_[chosen];
            const Range span=blocks.sites(chosen);
            const Count site=sequence[node.next];
            shelves_[node.shelf].erase(ranks_[site]);
            if (shelves_[node.shelf].empty()) stocked_&=~(Count{1}<<node.shelf);
            if (node.next==span.first) reserve_.open(chosen);
            cursor.issue(site);
            reserve_.advance(chosen,node.next);
            ++node.next;
            for (const Reader& reader : window_.readers(site)) {
                const Count to=blocks.owner(reader.site);
                if (to==chosen) continue;
                --nodes_[to].missing;
                if (!nodes_[to].missing) arrive(blocks,cursor,to);
            }
            if (node.next!=span.end) resume(blocks,cursor,chosen);
        }
        cursor.close();
        return true;
    }
private:
    void describe() {
        const Count n=window_.size();
        Residency& storage=scratch_.described;
        // Definitions, imports and one read per edge.
        storage.reset(window_.architecture(),n,window_.edges()+window_.values(),window_.through());
        names_.resize(window_.values());
        for (Count v=n;v<window_.values();++v) names_[v]=storage.incoming(window_.bank(v));
        for (Count i=0U;i<n;++i) {
            for (const Read& read : window_.reads(i))
                if (read.holds) storage.read(Site{i},names_[read.value]);
            names_[i]=storage.define(Site{i},window_.bank(i));
        }
        for (Count v=0U;v<window_.values();++v)
            if (window_.kept(v)) storage.retain(names_[v]);
        storage.start();
    }

    // The shelves hold sites in the order of the known work that remains
    // behind each, demand beyond the window included. A delay without a
    // bound does not count here. It would raise everything ahead of it and
    // open storage long before it is needed. It counts as uncovered delay
    // when a reader is weighed. The ranking depends on the edges alone, so
    // one serves every order of the window.
    void rank(const std::span<const Count> sequence) {
        const Count n=window_.size();
        remaining_.resize(n);
        keys_.resize(n);
        ranks_.resize(n);
        for (Count k=n;k>0U;--k) {
            const Count site=sequence[k-1U];
            const dispatch::Service& service=window_.service(site);
            Tick after=service.demand;
            for (const Reader& reader : window_.readers(site)) after=std::max(after,remaining_[reader.site]);
            remaining_[site]=after+service.minimum;
            keys_[site]=Key{remaining_[site],site};
        }
        std::sort(keys_.begin(),keys_.end(),Sooner{});
        for (Count r=0U;r<n;++r) ranks_[keys_[r].site]=r;
    }

    // Everything the block reads has been issued. Its summary gives the
    // earliest opening from which it never waits on an input.
    void arrive(const Blocks& blocks,Cursor& cursor,const Count b) {
        Node& node=nodes_[b];
        const std::span<const Read> inputs=blocks.inputs(b);
        if (blocks.singles()) {
            // One site waits for its latest input and for nothing inside.
            for (const Read& read : inputs) later(node.ready,cursor.date(read.value));
            queue(Waiting{std::max(node.ready.minimum,release(blocks,cursor,b,node.ready.minimum)),b});
            return;
        }
        const Delay own=blocks.delay(b,Blocks::launch,Blocks::last);
        for (Count k=0U;k<inputs.size();++k) {
            const Dates when=cursor.date(inputs[k].value);
            const Delay reach=blocks.delay(b,Blocks::input(k),Blocks::last);
            const std::int64_t quick=static_cast<std::int64_t>(when.minimum)+reach.minimum-own.minimum;
            const std::int64_t slow=static_cast<std::int64_t>(when.padded)+reach.padded-own.padded;
            if (quick>0) node.ready.minimum=std::max(node.ready.minimum,static_cast<Tick>(quick));
            if (slow>0) node.ready.padded=std::max(node.ready.padded,static_cast<Tick>(slow));
        }
        queue(Waiting{std::max(node.ready.minimum,release(blocks,cursor,b,node.ready.minimum)),b});
    }

    // An open block's next site waits only for its own operands.
    void resume(const Blocks& blocks,Cursor& cursor,const Count b) {
        Tick date=0U;
        for (const Read& read : window_.reads(blocks.sequence()[nodes_[b].next]))
            date=std::max(date,cursor.date(read.value).minimum);
        queue(Waiting{date,b});
    }

    void queue(const Waiting next) {
        waiting_.push_back(next);
        std::push_heap(waiting_.begin(),waiting_.end(),Later{});
    }

    [[nodiscard]] Waiting take() {
        std::pop_heap(waiting_.begin(),waiting_.end(),Later{});
        const Waiting next=waiting_.back();
        waiting_.pop_back();
        return next;
    }

    [[nodiscard]] bool unopened(const Blocks& blocks,const Count b) const noexcept {
        const bool result=nodes_[b].next==blocks.sites(b).first;
        return result;
    }

    // Work that opens storage holds it until its reader runs. While there
    // is more slack than lead, starting it later costs no time and leaves
    // the storage to work that is needed sooner.
    [[nodiscard]] Tick release(const Blocks& blocks,Cursor& cursor,const Count b,const Tick earliest) noexcept {
        if (!unopened(blocks,b) || !reserve_.grows(b)) return 0U;
        const Tick behind=scratch_.rows[blocks.sequence()[nodes_[b].next]].tail.minimum;
        const Tick slack=past(cursor.clock().floor(),behind);
        ahead_=std::max(ahead_,past(slack,earliest));
        if (lead_==unlimited) return 0U;
        return past(slack,lead_);
    }

    [[nodiscard]] Priority weigh(const Blocks& blocks,Cursor& cursor,const Count b) const noexcept {
        const Ready& clock=cursor.clock();
        const Node& node=nodes_[b];
        const Count site=blocks.sequence()[node.next];
        cursor.hold(site);
        Priority own=clock.price(Candidate{Site{site}});
        own.remaining=remaining_[site];
        const Range span=blocks.sites(b);
        if (span.end-span.first==1U || !unopened(blocks,b)) return own;
        const Dates now=clock.launched();
        const Tick early=std::max(own.launch,node.ready.minimum);
        const Tick late=std::max(now.padded+past(own.launch,now.minimum),node.ready.padded);
        const Tick exposed=past(past(late,now.padded),past(early,now.minimum));
        const Tick slack=past(clock.floor(),early+scratch_.rows[site].tail.minimum);
        const Priority result{early,early+std::min(slack,exposed),own.remaining,own.site,false,false};
        return result;
    }

    static constexpr Count shelf_count=9U;
    struct Choice { Priority priority{}; Count block{}; Count shelf{shelf_count}; };
    // How far into one shelf this choice has looked.
    struct Look { Count at{}; Count taken{}; };

    void admit(const Blocks& blocks,const Count b) {
        const Count site=blocks.sequence()[nodes_[b].next];
        const Count lane=static_cast<Count>(window_.service(site).lane);
        Count need=0U;
        if (unopened(blocks,b)) need=reserve_.grows(b)?2U:1U;
        nodes_[b].shelf=3U*lane+need;
        shelves_[nodes_[b].shelf].insert(ranks_[site]);
        stocked_|=Count{1}<<nodes_[b].shelf;
    }

    [[nodiscard]] bool roomy(const Blocks& blocks,const Pressure cap,const Count b) const noexcept {
        const bool result=!unopened(blocks,b) || reserve_.room(b,cap);
        return result;
    }

    // Put forward the next block on a shelf that has room, if there is one
    // among the first few.
    void pull(const Blocks& blocks,Cursor& cursor,const Pressure cap,const Count shelf) {
        Look& look=looks_[shelf];
        while (look.taken<attention) {
            const Count at=shelves_[shelf].next(look.at);
            if (at==Shelf::none) return;
            look.at=at+1U;
            ++look.taken;
            const Count b=blocks.owner(keys_[at].site);
            if (!roomy(blocks,cap,b)) continue;
            choices_.push_back(Choice{weigh(blocks,cursor,b),b,shelf});
            return;
        }
    }

    [[nodiscard]] Count best_safe(const Blocks& blocks,Cursor& cursor,const Pressure cap) {
        while (!choices_.empty()) {
            std::size_t best=0U;
            for (std::size_t k=1U;k<choices_.size();++k)
                if (choices_[k].priority.before(choices_[best].priority)) best=k;
            const Count b=choices_[best].block;
            if (!unopened(blocks,b) || reserve_.safe(b,cap)) return b;
            const Count shelf=choices_[best].shelf;
            choices_[best]=choices_.back();
            choices_.pop_back();
            if (shelf!=shelf_count) pull(blocks,cursor,cap,shelf);
        }
        return none;
    }

    [[nodiscard]] Count choose(const Blocks& blocks,Cursor& cursor,const Pressure cap) {
        const Tick now=cursor.clock().launched().minimum;
        while (!waiting_.empty() && waiting_.front().date<=now) {
            const Count b=take().block;
            // The floor rises when the order falls behind, and slack with
            // it. Look again a fixed number of times, if much has changed.
            const Tick date=release(blocks,cursor,b,now);
            if (past(date,now)>lead_/2U && nodes_[b].deferred<deferrals) {
                ++nodes_[b].deferred;
                queue(Waiting{date,b});
            } else admit(blocks,b);
        }
        choices_.clear();
        // A shelf holds one kind of work that can launch at the same time,
        // in order of remaining work. Its first member with room is its
        // best, unless delays may differ. Then weigh several.
        const Count width=window_.certain() && window_.plain()?1U:attention;
        for (Count left=stocked_;left;left&=left-1U) {
            const Count shelf=static_cast<Count>(std::countr_zero(left));
            looks_[shelf]=Look{};
            for (Count k=0U;k<width;++k) pull(blocks,cursor,cap,shelf);
        }
        Count chosen=best_safe(blocks,cursor,cap);
        // Nothing here can go now. Let the clock run to the next arrival.
        // Each entry leaves the queue once, so these rounds stay linear.
        while (chosen==none && !waiting_.empty()) {
            const Tick date=waiting_.front().date;
            while (!waiting_.empty() && waiting_.front().date==date) {
                const Count b=take().block;
                admit(blocks,b);
                if (roomy(blocks,cap,b)) choices_.push_back(Choice{weigh(blocks,cursor,b),b});
            }
            chosen=best_safe(blocks,cursor,cap);
        }
        // An open block is always on a shelf of its own kind or waiting, and
        // needs no room. So nothing is open here and the base goes on.
        if (chosen==none) chosen=reserve_.front();
        return chosen;
    }

    const Window& window_;
    Scratch& scratch_;
    Tick lead_{unlimited};
    Tick ahead_{};
    Reserve fresh_{};
    Reserve reserve_{};
    std::vector<Version> names_{};
    std::vector<Tick> remaining_{};
    std::vector<Node> nodes_{};
    std::vector<Key> keys_{};
    std::vector<Count> ranks_{};
    std::vector<Waiting> waiting_{};
    std::vector<Choice> choices_{};
    std::array<Shelf,shelf_count> shelves_{};
    std::array<Look,shelf_count> looks_{};
    // One bit for each shelf that holds anything.
    Count stocked_{};
};

// Finish one result before starting the next: a sequence that holds few
// values. Each goal is a site whose value nothing in the window holds.
// Sources are taken in order of the storage they need, greatest first,
// which is minimal for a tree (Sethi and Ullman). Goals keep their order.
class DepthFirst final {
public:
    explicit DepthFirst(const Window& window) : window_(window) {}

    // Valid until the next call.
    [[nodiscard]] std::span<const Count> sequence() & {
        const Count n=window_.size();
        sections();
        collect();
        prepare();
        for (Count goal=0U;goal<n;++goal) {
            if (window_.holders(goal) || placed_[goal]) continue;
            stack_.push_back(Step{goal,first(goal)});
            while (!stack_.empty()) {
                Step& top=stack_.back();
                while (top.next<sources_end_[top.site] && placed_[sources_[top.next]]) ++top.next;
                if (placed_[top.site]) {
                    stack_.pop_back();
                    continue;
                }
                if (top.next==sources_end_[top.site]) {
                    const Count site=top.site;
                    stack_.pop_back();
                    place(site);
                    continue;
                }
                const Count source=sources_[top.next];
                ++top.next;
                stack_.push_back(Step{source,first(source)});
            }
        }
        if (order_.size()!=n) throw std::logic_error("window has a site without a goal");
        const std::span<const Count> result(order_);
        return result;
    }
private:
    struct Step { Count site{}; Count next{}; };

    [[nodiscard]] Count first(const Count site) const noexcept {
        if (!site) return 0U;
        return sources_end_[site-1U];
    }

    // An ordered effect can wait for much earlier work, as a store does for
    // every load. Finish what each such site feeds before the effect, so only
    // values that must cross it stay open. A site's level counts the ordering
    // edges behind it. Whatever needs the effect has a higher level than the
    // work the effect waits for, so staying on one level never comes back.
    void sections() {
        const Count n=window_.size();
        level_.assign(n,0U);
        apex_.resize(n);
        for (Count i=0U;i<n;++i) {
            for (const Read& read : window_.reads(i)) {
                if (read.value>=n) continue;
                const Count passed=static_cast<Count>(!read.holds);
                level_[i]=std::max(level_[i],level_[read.value]+passed);
            }
        }
        for (Count end=n;end>0U;--end) {
            const Count i=end-1U;
            apex_[i]=i;
            if (window_.holders(i)!=1U || window_.kept(i)) continue;
            for (const Reader& reader : window_.readers(i)) {
                if (!reader.holds || level_[reader.site]!=level_[i] ||
                    window_.bank(reader.site)==Bank::none) continue;
                apex_[i]=apex_[reader.site];
            }
        }
    }

    void collect() {
        const Count n=window_.size();
        need_.assign(n,1U);
        sources_.clear();
        sources_.reserve(window_.edges());
        sources_end_.resize(n);
        for (Count i=0U;i<n;++i) {
            // Effects come before values, so a value is not held across them.
            for (const Read& read : window_.reads(i))
                if (read.value<n && !read.holds) sources_.push_back(apex_[read.value]);
            const Count data=static_cast<Count>(sources_.size());
            for (const Read& read : window_.reads(i)) {
                if (read.value>=n || !read.holds) continue;
                Count at=static_cast<Count>(sources_.size());
                sources_.push_back(read.value);
                while (at>data && need_[sources_[at-1U]]<need_[read.value]) {
                    sources_[at]=sources_[at-1U];
                    --at;
                }
                sources_[at]=read.value;
            }
            Count held=0U;
            for (Count k=data;k<sources_.size();++k) {
                need_[i]=std::max(need_[i],need_[sources_[k]]+held);
                ++held;
            }
            sources_end_[i]=static_cast<Count>(sources_.size());
        }
    }

    void prepare() {
        const Count n=window_.size();
        missing_.assign(n,0U);
        placed_.assign(n,0U);
        holders_.resize(window_.values());
        ready_.clear();
        stack_.clear();
        order_.clear();
        for (Count v=0U;v<window_.values();++v) holders_[v]=window_.holders(v);
        for (Count i=0U;i<n;++i)
            for (const Read& read : window_.reads(i)) missing_[i]+=static_cast<Count>(read.value<n);
    }

    // Whatever becomes ready and needs no more storage than it frees goes at
    // once, so an ordered effect that forces many strands to start does not
    // leave them all open.
    void place(const Count next) {
        ready_.push_back(next);
        while (!ready_.empty()) {
            const Count site=ready_.back();
            ready_.pop_back();
            order_.push_back(site);
            placed_[site]=1U;
            for (const Read& read : window_.reads(site))
                holders_[read.value]-=static_cast<Count>(read.holds);
            for (const Reader& reader : window_.readers(site)) {
                --missing_[reader.site];
                if (!missing_[reader.site] && shrinks(reader.site)) ready_.push_back(reader.site);
            }
        }
    }

    [[nodiscard]] bool shrinks(const Count site) const noexcept {
        std::int32_t integers=0;
        std::int32_t vectors=0;
        if (window_.holders(site) || window_.kept(site)) {
            integers+=static_cast<std::int32_t>(window_.bank(site)==Bank::integer);
            vectors+=static_cast<std::int32_t>(window_.bank(site)==Bank::vector);
        }
        for (const Read& read : window_.reads(site)) {
            if (!read.holds || holders_[read.value]!=1U || window_.kept(read.value)) continue;
            integers-=static_cast<std::int32_t>(window_.bank(read.value)==Bank::integer);
            vectors-=static_cast<std::int32_t>(window_.bank(read.value)==Bank::vector);
        }
        const bool result=integers<=0 && vectors<=0;
        return result;
    }

    const Window& window_;
    std::vector<Count> level_{};
    std::vector<Count> apex_{};
    std::vector<Count> need_{};
    std::vector<Count> sources_{};
    std::vector<Count> sources_end_{};
    std::vector<Count> missing_{};
    std::vector<Count> holders_{};
    std::vector<unsigned char> placed_{};
    std::vector<Count> ready_{};
    std::vector<Step> stack_{};
    std::vector<Count> order_{};
};

enum class Source : std::uint8_t { incoming, site, block };

struct Best {
    Trace trace{};
    Source source{Source::incoming};
};

// Equal weight on the short and the long clock.
[[nodiscard]] Tick score(const Trace& trace) noexcept {
    const Tick sum=trace.finish.minimum+trace.finish.padded;
    return sum;
}

// Most windows arrive at their bound and within the budget. This finds out
// from the caller's spans alone, in one walk back and one forward, and
// builds nothing. It answers for the common shape: one clock, no gate or
// drain, and edges grouped by reader in row order. Anything else, broken
// input included, is left to the full path.
class Glance final {
public:
    // The price of the incoming order if no other can beat its time.
    [[nodiscard]] std::optional<Claim> settled(const Graph& graph) {
        const std::size_t n=graph.rows.size();
        const std::size_t total=n+graph.live_in.size();
        if (!n || total>maximum_sites || graph.exits>graph.live_out.size()) return std::nullopt;
        const Budget limits=budget(graph.architecture);
        values_.assign(total,Value{});
        for (const LiveOut& out : graph.live_out) {
            if (out.value>=total || (out.exit!=no_exit && out.exit>=graph.exits)) return std::nullopt;
            if (out.holds) values_[out.value].last=forever;
        }
        // Backwards: the work behind each site and the last reader to hold
        // each value.
        Tick known=0U;
        Count reads=0U;
        Count products=0U;
        Tick longest=0U;
        std::size_t edge=graph.edges.size();
        for (std::size_t k=n;k>0U;--k) {
            const Count site=static_cast<Count>(k-1U);
            const Row& row=graph.rows[site];
            if (!row.minimum || row.padding || row.endless || row.flow!=Flow::plain ||
                row.lane>dispatch::Lane::product || row.bank>Bank::unknown) return std::nullopt;
            known+=row.minimum;
            reads+=static_cast<Count>(row.lane==dispatch::Lane::memory);
            products+=static_cast<Count>(row.lane==dispatch::Lane::product);
            Value& own=values_[site];
            own.path+=row.minimum;
            longest=std::max(longest,own.path);
            for (;edge>0U && graph.edges[edge-1U].reader.index==site;--edge) {
                const Edge& from=graph.edges[edge-1U];
                if (from.value>=total || (from.value<n && from.value>=site)) return std::nullopt;
                Value& value=values_[from.value];
                value.path=std::max(value.path,own.path);
                if (from.holds && value.last==none) value.last=site;
            }
        }
        // An edge is left over if the readers were not in order.
        if (edge || known>=horizon/2U) return std::nullopt;
        const Tick slots=std::max(spread(static_cast<Count>(n),limits.issue),
                                  std::max(spread(reads,limits.memory),Tick{products}));
        Tick floor=std::max(longest,slots);
        Pressure live=graph.through;
        for (std::size_t k=0U;k<graph.live_in.size();++k) {
            const LiveIn& in=graph.live_in[k];
            Value& value=values_[n+k];
            if (in.bank>Bank::unknown || in.arrival.minimum!=in.arrival.padded ||
                in.arrival.minimum>=horizon/2U) return std::nullopt;
            value.early=in.arrival.minimum;
            value.done=in.arrival.minimum;
            if (value.last!=none) count(live,in.bank,1);
        }
        Pressure peak=live;
        Tick now=0U;
        Tick finish=0U;
        Count issued=0U;
        Count memory=0U;
        Count heavy=0U;
        for (std::size_t k=0U;k<n;++k) {
            const Count site=static_cast<Count>(k);
            const Row& row=graph.rows[k];
            Tick early=0U;
            Tick ready=0U;
            for (;edge<graph.edges.size() && graph.edges[edge].reader.index==site;++edge) {
                const Edge& from=graph.edges[edge];
                Value& value=values_[from.value];
                early=std::max(early,value.early);
                ready=std::max(ready,value.done);
                if (value.last!=site) continue;
                // Read once even if the edge repeats.
                value.last=none;
                const Bank bank=from.value<n?graph.rows[from.value].bank:graph.live_in[from.value-n].bank;
                count(live,bank,-1);
            }
            Value& own=values_[k];
            if (own.last!=none) count(live,row.bank,1);
            peak.integer=std::max(peak.integer,live.integer);
            peak.vector=std::max(peak.vector,live.vector);
            peak.unresolved=std::max(peak.unresolved,live.unresolved);
            const bool access=row.lane==dispatch::Lane::memory;
            const bool product=row.lane==dispatch::Lane::product;
            const bool full=(issued==limits.issue) | (access & (memory==limits.memory)) | (product & (heavy!=0U));
            const Tick at=std::max(now+static_cast<Tick>(full),ready);
            const Count same=static_cast<Count>(at==now);
            issued=issued*same+1U;
            memory=memory*same+static_cast<Count>(access);
            heavy=heavy*same+static_cast<Count>(product);
            now=at;
            floor=std::max(floor,early+own.path);
            own.early=early+row.minimum;
            own.done=at+row.minimum;
            finish=std::max(finish,own.done);
        }
        if (finish!=floor || !fits(peak,limits)) return std::nullopt;
        return claim(Dates{finish,finish},true,peak);
    }
private:
    static constexpr Count forever=none-1U;
    struct Value {
        Tick path{};
        Tick early{};
        Tick done{};
        Count last{none};
    };
    [[nodiscard]] static Tick spread(const Count work,const Count width) noexcept {
        const Tick ticks=(Tick{work}+width-1U)/width;
        return ticks;
    }
    std::vector<Value> values_{};
};

// The incoming order priced on its own, and the least any order can cost.
// This needs the reads only.
class Entry final {
public:
    explicit Entry(const Window& window) : window_(window) {}

    void price(Scratch& scratch,Trace& trace) {
        const Count n=window_.size();
        std::vector<ReadyRow>& rows=scratch.rows;
        rows.resize(n);
        for (Count i=0U;i<n;++i) rows[i].service=window_.service(i);
        Ready& clock=scratch.clock.emplace(window_.architecture(),rows);
        path_.assign(n,Dates{});
        for (Count k=n;k>0U;--k) {
            const Count site=k-1U;
            const dispatch::Service& service=window_.service(site);
            Dates& own=path_[site];
            own.minimum+=service.minimum;
            own.padded+=Tick{service.minimum}+service.padding;
            for (const Read& read : window_.reads(site)) {
                if (read.value>=n) continue;
                clock.follow(Site{read.value},Site{site});
                later(path_[read.value],own);
            }
        }
        // Slots and paths by the clock's own bound, then the paths that begin
        // with a late arrival.
        const Tick slots=clock.floor();
        floor_=Dates{slots,slots};
        if (!window_.plain()) later(floor_,exclusive());
        early_.resize(n);
        done_.resize(n);
        left_.resize(window_.values());
        for (Count v=0U;v<window_.values();++v) left_[v]=window_.holders(v);
        Pressure live=window_.through();
        for (Count v=n;v<window_.values();++v)
            if (left_[v] || window_.kept(v)) count(live,window_.bank(v),1);
        trace.peak=live;
        trace.order.resize(n);
        trace.launches.resize(n);
        Dates barrier{};
        for (Count site=0U;site<n;++site) {
            const dispatch::Service& service=window_.service(site);
            const Dates cost{service.minimum,Tick{service.minimum}+service.padding};
            const bool drain=window_.flow(site)==Flow::drain;
            Dates start{};
            Dates ready=barrier;
            if (drain) later(ready,clock.finish());
            for (const Read& read : window_.reads(site)) {
                if (read.value<n) {
                    later(start,early_[read.value]);
                    later(ready,done_[read.value]);
                } else {
                    later(start,window_.arrival(read.value));
                    later(ready,window_.arrival(read.value));
                }
                if (!read.holds) continue;
                --left_[read.value];
                if (!left_[read.value] && !window_.kept(read.value)) count(live,window_.bank(read.value),-1);
            }
            if (window_.holders(site) || window_.kept(site)) count(live,window_.bank(site),1);
            raise(trace.peak,live);
            clock.release(Site{site},ready);
            done_[site]=clock.issue(Site{site});
            if (window_.flow(site)!=Flow::plain) later(barrier,done_[site]);
            trace.order[site]=site;
            trace.launches[site]=clock.launched();
            later(floor_,Dates{start.minimum+path_[site].minimum,start.padded+path_[site].padded});
            early_[site]=Dates{start.minimum+cost.minimum,start.padded+cost.padded};
        }
        trace.finish=clock.finish();
    }
    // No order of this window can finish earlier, on either clock.
    [[nodiscard]] Dates floor() const noexcept { return floor_; }
private:
    // A drain shares no tick with anything else. All of them together add to
    // the longest path of the other work, whichever way they are ordered.
    [[nodiscard]] Dates exclusive() {
        const Count n=window_.size();
        early_.assign(n,Dates{});
        Dates drains{};
        Dates rest{};
        for (Count site=0U;site<n;++site) {
            const dispatch::Service& service=window_.service(site);
            const Dates cost{service.minimum,Tick{service.minimum}+service.padding};
            Dates& end=early_[site];
            for (const Read& read : window_.reads(site))
                if (read.value<n) later(end,early_[read.value]);
            Dates& sum=window_.flow(site)==Flow::drain?drains:end;
            sum.minimum+=cost.minimum;
            sum.padded+=cost.padded;
            later(rest,end);
        }
        const Dates result{drains.minimum+rest.minimum,drains.padded+rest.padded};
        return result;
    }
    static void raise(Pressure& peak,const Pressure live) noexcept {
        peak.integer=std::max(peak.integer,live.integer);
        peak.vector=std::max(peak.vector,live.vector);
        peak.unresolved=std::max(peak.unresolved,live.unresolved);
    }
    const Window& window_;
    std::vector<Dates> path_{};
    std::vector<Dates> early_{};
    std::vector<Dates> done_{};
    std::vector<Count> left_{};
    Dates floor_{};
};

class Search final {
public:
    explicit Search(Window& window) :
        window_(window),entry_(window),solver_(window,scratch_),deep_order_(window) {}

    void run(const Grain grain,const bool relief,Audit& audit) {
        limits_=budget(window_.architecture());
        line_=on_line(limits_);
        // Relief belongs to the published budgets. On the line a value
        // that does not fit is charged in the times instead.
        relief_=relief && !line_;
        best_.source=Source::incoming;
        cap_=ceiling(Pressure{},limits_);
        entry_.price(scratch_,incoming_);
        ++audit.passes;
        if (settled(incoming_)) {
            ++audit.settled;
            return;
        }
        window_.index();
        solver_.attach(incoming_.order);
        if (watched()) old_=leave(incoming_,old_exits_);
        // The longest wait anything here can cause and has a bound. Four of
        // them leave room to keep several strands in flight.
        leads_={unlimited,window_.longest(),4U*window_.longest()};
        // First by single sites, over the incoming order and over the one
        // that holds the least.
        given_.single(window_,incoming_.order);
        round(given_,Source::site,audit);
        if (done()) return;
        const std::span<const Count> deep=deep_order_.sequence();
        deep_.single(window_,deep);
        // The same base would give the same orders again.
        if (!std::equal(deep.begin(),deep.end(),incoming_.order.begin())) round(deep_,Source::site,audit);
        if (!fits(current().peak,limits_)) {
            // Neither base fits. Hold no more than the one that holds less,
            // and if that finds nothing, no more than the incoming order.
            const Pressure crest=ceiling(solver_.crest(deep_),limits_);
            const Pressure old=ceiling(incoming_.peak,limits_);
            if (within(crest,old)) {
                cap_=crest;
                round(deep_,Source::site,audit);
            }
            if (best_.source==Source::incoming) {
                cap_=old;
                round(given_,Source::site,audit);
            }
            cap_=ceiling(current().peak,limits_);
        }
        if (grain==Grain::site || best_.source==Source::incoming || !window_.plain()) return;
        // Then by blocks of the best order so far. Its waits are the ones
        // left to fill. Whole strands carry their waits along. When they no
        // longer help, cut at each remaining wait and try once more.
        Tick patience=unlimited;
        for (Count level=1U;level<=maximum_levels && !done();++level) {
            const Tick before=score(best_.trace);
            if (grain==Grain::repeated) {
                cut_.single(window_,best_.trace.order);
                round(cut_,Source::site,audit);
            } else {
                cut_.cut(window_,best_.trace.order,best_.trace.launches,patience);
                audit.blocks+=cut_.size();
                round(cut_,Source::block,audit);
            }
            if (score(best_.trace)<before) {
                audit.levels=std::max(audit.levels,level);
                continue;
            }
            if (grain==Grain::repeated || patience!=unlimited) break;
            patience=1U;
        }
    }
    [[nodiscard]] Source source() const noexcept { return best_.source; }
    [[nodiscard]] const Trace& incoming() const noexcept { return incoming_; }
    // The incoming order if nothing better was found.
    [[nodiscard]] const Trace& current() const noexcept {
        if (best_.source==Source::incoming) return incoming_;
        return best_.trace;
    }

private:
    // What the work after an open end can observe: when each kind of site
    // could launch next, when memory settles and when each value arrives.
    struct Exit {
        std::array<Dates,3> lanes{};
        Dates stored{};
        Dates accessed{};
    };
    [[nodiscard]] static bool after(const Dates a,const Dates b) noexcept {
        const bool result=a.minimum>b.minimum || a.padded>b.padded;
        return result;
    }
    // Anything beyond the finish to compare.
    [[nodiscard]] bool watched() const noexcept {
        const bool result=window_.open() || window_.exit_count()!=0U;
        return result;
    }
    [[nodiscard]] Exit leave(const Trace& trace,std::vector<Dates>& exits) {
        const Count n=window_.size();
        dates_.resize(n);
        Exit exit{};
        std::array<Dates,3> used{};
        Dates barrier{};
        const Dates end=trace.launches.back();
        for (Count k=0U;k<n;++k) {
            const Count site=trace.order[k];
            const dispatch::Service& service=window_.service(site);
            const Dates at=trace.launches[k];
            const Dates done{at.minimum+service.minimum,at.padded+service.minimum+service.padding};
            dates_[site]=done;
            if (window_.flow(site)!=Flow::plain) later(barrier,done);
            const std::size_t lane=static_cast<std::size_t>(service.lane);
            const Dates same{static_cast<Tick>(at.minimum==end.minimum),static_cast<Tick>(at.padded==end.padded)};
            used[0].minimum+=same.minimum;
            used[0].padded+=same.padded;
            if (lane) {
                used[lane].minimum+=same.minimum;
                used[lane].padded+=same.padded;
            }
            if (service.lane!=dispatch::Lane::memory) continue;
            later(exit.accessed,done);
            if (window_.bank(site)==Bank::none) later(exit.stored,done);
        }
        const std::array<Count,3> width{limits_.issue,limits_.memory,1U};
        for (std::size_t lane=0U;lane<3U;++lane) {
            const bool full=used[0].minimum==limits_.issue || used[lane].minimum==width[lane];
            const bool slow=used[0].padded==limits_.issue || used[lane].padded==width[lane];
            exit.lanes[lane]=Dates{end.minimum+static_cast<Tick>(full),end.padded+static_cast<Tick>(slow)};
            later(exit.lanes[lane],barrier);
        }
        exits.assign(window_.exit_count(),Dates{});
        for (const LiveOut& out : window_.exits()) {
            const Dates date{dates_[out.value].minimum+out.demand,dates_[out.value].padded+out.demand};
            later(exits[out.exit],date);
        }
        return exit;
    }
    // How the candidate's exits compare with the incoming ones. Later if
    // any is, whatever the others gain. Total orders two that are not.
    struct Exits { bool later{}; bool earlier{}; Tick total{}; };
    [[nodiscard]] Exits leaving() {
        Exits result{};
        if (!watched()) return result;
        const Exit now=leave(candidate_,new_exits_);
        if (window_.open()) {
            result.later=after(now.stored,old_.stored) || after(now.accessed,old_.accessed);
            for (std::size_t lane=0U;lane<3U;++lane) result.later|=after(now.lanes[lane],old_.lanes[lane]);
        }
        for (std::size_t e=0U;e<new_exits_.size();++e) {
            result.later|=after(new_exits_[e],old_exits_[e]);
            result.earlier|=after(old_exits_[e],new_exits_[e]);
            result.total+=new_exits_[e].minimum+new_exits_[e].padded;
        }
        return result;
    }

    // At the bound on both clocks and within the budget. Stop at once, even
    // if fewer registers or an earlier exit might still be found.
    [[nodiscard]] bool settled(const Trace& trace) const noexcept {
        const Dates floor=entry_.floor();
        const bool result=trace.finish.minimum==floor.minimum && trace.finish.padded==floor.padded &&
                          fits(trace.peak,limits_);
        return result;
    }
    [[nodiscard]] bool done() const noexcept { return settled(current()); }
    void round(const Blocks& blocks,const Source source,Audit& audit) {
        if (done()) return;
        solver_.take(blocks);
        // If nothing was further ahead of need than the next lead, that lead
        // and the longer one after it would repeat the first order exactly.
        Tick ahead=unlimited;
        for (const Tick lead : leads_) {
            if (done()) return;
            if (lead!=unlimited && lead>=ahead) return;
            // A base over the cap promises nothing about its descendants.
            if (!solver_.arrange(blocks,cap_,lead,candidate_)) return;
            ++audit.passes;
            audit.overruns+=static_cast<Count>(!within(candidate_.peak,cap_));
            consider(source);
            if (lead==unlimited) ahead=solver_.ahead();
        }
    }
    [[nodiscard]] bool better(const Exits& exits) const {
        const Claim before=claim(incoming_.finish,window_.bounded(),incoming_.peak);
        const Claim after=claim(candidate_.finish,window_.bounded(),candidate_.peak);
        const bool unreal=fits(candidate_.peak,limits_) && !fits(incoming_.peak,limits_);
        if (unreal && relief_) return improves(before,after,limits_);
        // The exits of an order that fits are as real as its finish. On the
        // line the finish is compared with its evictions in it, below.
        if (exits.later) return false;
        if (!line_ && (candidate_.finish.minimum>incoming_.finish.minimum ||
                       candidate_.finish.padded>incoming_.finish.padded)) return false;
        if (improves(before,after,limits_)) return true;
        const bool result=exits.earlier && !worsens(before,after,limits_);
        return result;
    }
    void consider(const Source source) {
        const Exits exits=leaving();
        if (!better(exits)) return;
        // Least excess, then time, then the exits, then registers. On the
        // line the excess is in the time, charged on both clocks.
        const Tick over=excess(candidate_.peak,limits_);
        const Tick charge=line_?over*(eviction_lower+eviction_upper):0U;
        const std::array<Tick,4> now{line_?0U:over,score(candidate_)+charge,exits.total,
                                     Tick{candidate_.peak.integer}+candidate_.peak.vector};
        if (best_.source!=Source::incoming && !(now<held_)) return;
        held_=now;
        std::swap(best_.trace,candidate_);
        best_.source=source;
    }

    Window& window_;
    Scratch scratch_{};
    Entry entry_;
    Solver solver_;
    DepthFirst deep_order_;
    Blocks given_{};
    Blocks deep_{};
    Blocks cut_{};
    Budget limits_{};
    Pressure cap_{};
    std::array<Tick,3> leads_{};
    Trace incoming_{};
    Trace candidate_{};
    Best best_{};
    Exit old_{};
    std::vector<Dates> dates_{};
    std::vector<Dates> old_exits_{};
    std::vector<Dates> new_exits_{};
    std::array<Tick,4> held_{};
    bool relief_{};
    bool line_{};
};
} // namespace

// Brings linked sites together in an order that is already legal, after
// the search. Each move keeps it legal: a site moves up only past sites it
// does not read, and down only past sites that do not read it. A path to
// it through other sites would need one of them to read it directly, so
// the direct edges are enough. Linear in edges, and in sites for each move.
class Joiner final {
public:
    // order holds the sites by position. True if it changed.
    [[nodiscard]] bool join(const Graph& graph,std::vector<Count>& order) {
        const Count n=static_cast<Count>(graph.rows.size());
        describe(graph,n);
        place_.assign(n,none);
        for (Count k=0U;k<n;++k) place_[order[k]]=k;
        bool changed=false;
        for (const Link& link : graph.links) changed=bring(link,order) || changed;
        return changed;
    }
    [[nodiscard]] Count apart(const Graph& graph) const noexcept {
        Count result=0U;
        for (const Link& link : graph.links) result+=static_cast<Count>(place_[link.second.index]!=place_[link.first.index]+1U);
        return result;
    }

private:
    std::vector<Count> start_{};
    std::vector<Count> reads_{};
    std::vector<Count> place_{};
    std::vector<unsigned char> first_{};
    std::vector<unsigned char> second_{};

    void describe(const Graph& graph,const Count n) {
        first_.assign(n,0U);
        second_.assign(n,0U);
        for (const Link& link : graph.links) {
            const Count a=link.first.index;
            const Count b=link.second.index;
            if (a>=n || b>=n || a==b || first_[a] || second_[b]) throw std::invalid_argument("link");
            first_[a]=1U;
            second_[b]=1U;
        }
        start_.assign(n+1U,0U);
        for (const Edge& edge : graph.edges) {
            if (edge.value<n) ++start_[edge.reader.index+1U];
        }
        for (Count k=0U;k<n;++k) start_[k+1U]+=start_[k];
        reads_.resize(start_[n]);
        std::vector<Count>& fill=place_;
        fill.assign(start_.begin(),start_.end()-1);
        for (const Edge& edge : graph.edges) {
            if (edge.value<n) reads_[fill[edge.reader.index]++]=edge.value;
        }
    }
    // Whether site reads a site placed at first up to, not including, last.
    [[nodiscard]] bool reads_within(const Count site,const Count first,const Count last) const noexcept {
        for (Count j=start_[site];j<start_[site+1U];++j) {
            const Count at=place_[reads_[j]];
            if (at>=first && at<last) return true;
        }
        return false;
    }
    // Whether a site placed at first up to, not including, last reads site.
    [[nodiscard]] bool read_within(const std::vector<Count>& order,const Count site,const Count first,
                                   const Count last) const noexcept {
        for (Count k=first;k<last;++k) {
            const Count reader=order[k];
            for (Count j=start_[reader];j<start_[reader+1U];++j) {
                if (reads_[j]==site) return true;
            }
        }
        return false;
    }
    void move(std::vector<Count>& order,const Count from,const Count to) {
        const std::vector<Count>::iterator base=order.begin();
        if (from<to) std::rotate(base+from,base+from+1,base+to+1);
        else std::rotate(base+to,base+from,base+from+1);
        for (Count k=std::min(from,to);k<=std::max(from,to);++k) place_[order[k]]=k;
    }
    // Moves the second up to the first, or the first down to the second,
    // whichever the edges allow, in that order of preference.
    [[nodiscard]] bool bring(const Link& link,std::vector<Count>& order) {
        const Count a=link.first.index;
        const Count b=link.second.index;
        const Count pa=place_[a];
        const Count pb=place_[b];
        if (pb==pa+1U) return false;
        if (pa<pb) {
            // b up over pa+1..pb-1, or a down over the same sites.
            if (!reads_within(b,pa+1U,pb)) move(order,pb,pa+1U);
            else if (!read_within(order,a,pa+1U,pb)) move(order,pa,pb-1U);
            else return false;
            return true;
        }
        // b down over pb+1..pa, or a up over pb..pa-1.
        if (!read_within(order,b,pb+1U,pa+1U)) move(order,pb,pa);
        else if (!reads_within(a,pb,pa)) move(order,pa,pb);
        else return false;
        return true;
    }
};

struct Planner::State {
    // The search refers to the window, so neither may move.
    Glance glance{};
    Window window{};
    Search search{window};
    Joiner joiner{};
    std::vector<Site> order{};
    std::vector<Count> joined{};
    Audit audit{};
};

Planner::Planner() : state_(std::make_unique<State>()) {}
Planner::~Planner()=default;
Planner::Planner(Planner&& other) noexcept=default;
Planner& Planner::operator=(Planner&& other) noexcept=default;

const Audit& Planner::audit() const & noexcept { return (*state_).audit; }

Decision Planner::order(const Graph& graph,const Grain grain) & {
    Decision result=search(graph,grain);
    if (graph.links.empty()) return result;
    State& state=*state_;
    const Count n=static_cast<Count>(graph.rows.size());
    state.joined.resize(n);
    for (Count k=0U;k<n;++k) state.joined[k]=result.order.empty()?k:result.order[k].index;
    const bool changed=state.joiner.join(graph,state.joined);
    state.audit.links+=static_cast<Count>(graph.links.size());
    state.audit.apart+=state.joiner.apart(graph);
    if (!changed) return result;
    state.audit.joined_only+=static_cast<Count>(result.order.empty());
    state.order.resize(n);
    for (Count k=0U;k<n;++k) state.order[k]=Site{state.joined[k]};
    result.order=state.order;
    return result;
}

Decision Planner::search(const Graph& graph,const Grain grain) & {
    State& state=*state_;
    Audit& audit=state.audit;
    ++audit.windows;
    const std::optional<Claim> settled=state.glance.settled(graph);
    if (settled) {
        audit.sites+=static_cast<Count>(graph.rows.size());
        ++audit.passes;
        ++audit.settled;
        return Decision{{},*settled,*settled};
    }
    try {
        state.window.describe(graph);
    } catch (const std::length_error&) {
        ++audit.refused;
        throw;
    }
    audit.sites+=state.window.size();
    Grain chosen=grain;
    if (grain==Grain::automatic) chosen=state.window.size()<strand_sites?Grain::site:Grain::block;
    state.search.run(chosen,graph.relief,audit);
    const Trace& incoming=state.search.incoming();
    const Trace& kept=state.search.current();
    const bool bounded=state.window.bounded();
    const Budget limits=budget(graph.architecture);
    const bool over=!fits(incoming.peak,limits);
    audit.over+=static_cast<Count>(over);
    audit.relieved+=static_cast<Count>(over && fits(kept.peak,limits));
    Decision result{{},claim(incoming.finish,bounded,incoming.peak),claim(kept.finish,bounded,kept.peak)};
    if (state.search.source()==Source::incoming) return result;
    audit.by_site+=static_cast<Count>(state.search.source()==Source::site);
    audit.by_block+=static_cast<Count>(state.search.source()==Source::block);
    state.order.resize(kept.order.size());
    for (Count k=0U;k<kept.order.size();++k) state.order[k]=Site{kept.order[k]};
    result.order=state.order;
    return result;
}
} // namespace stx_priroda::stalls
