#include <stx_priroda/residency.hpp>
#include <stx_priroda/stalls.hpp>
#include "reserve.hpp"
#include "shelf.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <stdexcept>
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

[[nodiscard]] Claim claim(const Dates finish,const bool bounded,const Pressure peak) {
    if (!bounded) return Claim{Bound::at_least(finish.minimum),peak,finish.padded};
    // Dates count from the start of a window. A late start on the long clock
    // can leave less to wait for inside, so its finish is not always larger.
    const Tick highest=std::max(finish.padded,finish.minimum);
    return Claim{Bound::within(finish.minimum,highest-finish.minimum),peak,finish.padded};
}

// The state of one pass over a window: Ready keeps both clocks, Residency
// the exact storage. Issuing a site is the only way to advance either, so
// the finish and peak at the end are a full replay of the order chosen.
class Cursor final {
public:
    Cursor(const Window& window,const Residency& storage,std::vector<ReadyRow>& rows,
           std::vector<Dates>& dates,Trace& trace,const std::span<const Count> sequence) :
        window_(window),dates_(dates),trace_(trace),storage_(storage),
        ready_(window.architecture(),prepare(window,rows)) {
        const Count n=window.size();
        for (Count k=n;k>0U;--k) {
            const Count site=sequence[k-1U];
            for (const Read& read : window.reads(site))
                if (read.value<n) ready_.follow(Site{read.value},Site{site});
        }
        dates_.assign(window.values(),Dates{});
        for (Count v=n;v<window.values();++v) {
            dates_[v]=window.arrival(v);
            for (const Reader& reader : window.readers(v)) ready_.release(Site{reader.site},dates_[v]);
        }
        trace_.order.clear();
        trace_.launches.clear();
    }
    void issue(const Count site) {
        const Dates done=ready_.issue(Site{site});
        const Dates launch=ready_.launched();
        storage_.issue(Site{site},launch);
        dates_[site]=done;
        for (const Reader& reader : window_.readers(site)) ready_.release(Site{reader.site},done);
        trace_.order.push_back(site);
        trace_.launches.push_back(launch);
    }
    void close() {
        trace_.finish=ready_.finish();
        trace_.peak=storage_.peak();
    }
    [[nodiscard]] const Ready& clock() const noexcept { return ready_; }
    [[nodiscard]] Dates date(const Count value) const noexcept { return dates_[value]; }
private:
    [[nodiscard]] static std::span<ReadyRow> prepare(const Window& window,std::vector<ReadyRow>& rows) {
        rows.resize(window.size());
        for (Count i=0U;i<window.size();++i) rows[i].service=window.service(i);
        const std::span<ReadyRow> all(rows);
        return all;
    }
    const Window& window_;
    std::vector<Dates>& dates_;
    Trace& trace_;
    Residency storage_;
    Ready ready_;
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
    explicit Solver(const Window& window) : window_(window) { describe(); }

    void walk(const std::span<const Count> sequence,Trace& trace) {
        Cursor cursor(window_,storage_,rows_,dates_,trace,sequence);
        rank(sequence);
        bound(sequence,cursor.clock().floor());
        for (const Count site : sequence) cursor.issue(site);
        cursor.close();
    }

    // Order blocks as nodes. A block opens as a whole, with its storage
    // reserved to the end, and then runs stall by stall. Each wait inside
    // it is open to every other block. One rule makes both choices: the
    // earliest launch, then the least delay still uncovered, then the most
    // work remaining, then incoming order. False, and no trace, if the base
    // sequence itself needs more than the cap. Call walk first.
    // The most the base sequence of these blocks holds.
    [[nodiscard]] Pressure crest(const Blocks& blocks) {
        reserve_.reset(window_,blocks);
        return reserve_.crest();
    }

    [[nodiscard]] bool arrange(const Blocks& blocks,const Pressure cap,const Tick lead,Trace& trace) {
        reserve_.reset(window_,blocks);
        if (!reserve_.fits(cap)) return false;
        lead_=lead;
        const Count m=blocks.size();
        const Count n=window_.size();
        const std::span<const Count> sequence=blocks.sequence();
        Cursor cursor(window_,storage_,rows_,dates_,trace,sequence);
        for (Shelf& shelf : shelves_) shelf.reset(n);
        waiting_.clear();
        nodes_.assign(m,Node{});
        for (Count b=0U;b<m;++b) nodes_[b].next=blocks[b].sites.first;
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
            const Range span=blocks[chosen].sites;
            const Count site=sequence[node.next];
            shelves_[node.shelf].erase(ranks_[site]);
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
    // No order of this window can finish earlier, on either clock.
    [[nodiscard]] Dates floor() const noexcept { return floor_; }

private:
    void describe() {
        const Count n=window_.size();
        // Definitions, imports and one read per edge.
        storage_.reset(window_.architecture(),n,window_.edges()+window_.values(),window_.through());
        std::vector<Version> names(window_.values());
        for (Count v=n;v<window_.values();++v) names[v]=storage_.incoming(window_.bank(v));
        for (Count i=0U;i<n;++i) {
            for (const Read& read : window_.reads(i))
                if (read.holds) storage_.read(Site{i},names[read.value]);
            names[i]=storage_.define(Site{i},window_.bank(i));
        }
        for (Count v=0U;v<window_.values();++v)
            if (window_.kept(v)) storage_.retain(names[v]);
        storage_.start();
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

    // The clock's own bound covers slots and dependent paths. Add when the
    // values from outside arrive, and the paths on the long clock.
    void bound(const std::span<const Count> sequence,const Tick slots) {
        const Count n=window_.size();
        path_.assign(n,Dates{});
        early_.assign(n,Dates{});
        for (Count k=n;k>0U;--k) {
            const Count site=sequence[k-1U];
            const dispatch::Service& service=window_.service(site);
            Dates after{};
            for (const Reader& reader : window_.readers(site)) {
                after.minimum=std::max(after.minimum,path_[reader.site].minimum);
                after.padded=std::max(after.padded,path_[reader.site].padded);
            }
            path_[site]=Dates{after.minimum+service.minimum,after.padded+service.minimum+service.padding};
        }
        floor_=Dates{slots,slots};
        for (const Count site : sequence) {
            Dates start{};
            for (const Read& read : window_.reads(site)) {
                Dates when{};
                if (read.value<n) {
                    const dispatch::Service& service=window_.service(read.value);
                    when=early_[read.value];
                    when.minimum+=service.minimum;
                    when.padded+=Tick{service.minimum}+service.padding;
                } else when=window_.arrival(read.value);
                start.minimum=std::max(start.minimum,when.minimum);
                start.padded=std::max(start.padded,when.padded);
            }
            early_[site]=start;
            floor_.minimum=std::max(floor_.minimum,start.minimum+path_[site].minimum);
            floor_.padded=std::max(floor_.padded,start.padded+path_[site].padded);
        }
    }

    // Everything the block reads has been issued. Its summary gives the
    // earliest opening from which it never waits on an input.
    void arrive(const Blocks& blocks,const Cursor& cursor,const Count b) {
        Node& node=nodes_[b];
        const Delay own=blocks.delay(b,Blocks::launch,Blocks::last);
        const std::span<const Read> inputs=blocks.inputs(b);
        for (Count k=0U;k<inputs.size();++k) {
            const Dates when=cursor.date(inputs[k].value);
            const Delay reach=blocks.delay(b,Blocks::input(k),Blocks::last);
            const std::int64_t quick=static_cast<std::int64_t>(when.minimum)+reach.minimum-own.minimum;
            const std::int64_t slow=static_cast<std::int64_t>(when.padded)+reach.padded-own.padded;
            if (quick>0) node.ready.minimum=std::max(node.ready.minimum,static_cast<Tick>(quick));
            if (slow>0) node.ready.padded=std::max(node.ready.padded,static_cast<Tick>(slow));
        }
        queue(Waiting{std::max(node.ready.minimum,release(blocks,cursor,b)),b});
    }

    // An open block's next site waits only for its own operands.
    void resume(const Blocks& blocks,const Cursor& cursor,const Count b) {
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
        const bool result=nodes_[b].next==blocks[b].sites.first;
        return result;
    }

    // Work that opens storage holds it until its reader runs. While there
    // is more slack than lead, starting it later costs no time and leaves
    // the storage to work that is needed sooner.
    [[nodiscard]] Tick release(const Blocks& blocks,const Cursor& cursor,const Count b) const noexcept {
        if (lead_==unlimited || !unopened(blocks,b) || !reserve_.grows(b)) return 0U;
        const Tick behind=rows_[blocks.sequence()[nodes_[b].next]].tail.minimum;
        const Tick date=past(cursor.clock().floor(),behind+lead_);
        return date;
    }

    [[nodiscard]] Priority weigh(const Blocks& blocks,const Cursor& cursor,const Count b) const noexcept {
        const Ready& clock=cursor.clock();
        const Node& node=nodes_[b];
        const Count site=blocks.sequence()[node.next];
        Priority own=clock.price(Candidate{Site{site}});
        own.remaining=remaining_[site];
        const Range span=blocks[b].sites;
        if (span.end-span.first==1U || !unopened(blocks,b)) return own;
        const Dates now=clock.launched();
        const Tick early=std::max(own.launch,node.ready.minimum);
        const Tick late=std::max(now.padded+past(own.launch,now.minimum),node.ready.padded);
        const Tick exposed=past(past(late,now.padded),past(early,now.minimum));
        const Tick slack=past(clock.floor(),early+rows_[site].tail.minimum);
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
    }

    [[nodiscard]] bool roomy(const Blocks& blocks,const Pressure cap,const Count b) const noexcept {
        const bool result=!unopened(blocks,b) || reserve_.room(b,cap);
        return result;
    }

    // Put forward the next block on a shelf that has room, if there is one
    // among the first few.
    void pull(const Blocks& blocks,const Cursor& cursor,const Pressure cap,const Count shelf) {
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

    [[nodiscard]] Count best_safe(const Blocks& blocks,const Cursor& cursor,const Pressure cap) {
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

    [[nodiscard]] Count choose(const Blocks& blocks,const Cursor& cursor,const Pressure cap) {
        const Tick now=cursor.clock().launched().minimum;
        while (!waiting_.empty() && waiting_.front().date<=now) {
            const Count b=take().block;
            // The floor rises when the order falls behind, and slack with
            // it. Look again a fixed number of times, if much has changed.
            const Tick date=release(blocks,cursor,b);
            if (past(date,now)>lead_/2U && nodes_[b].deferred<deferrals) {
                ++nodes_[b].deferred;
                queue(Waiting{date,b});
            } else admit(blocks,b);
        }
        choices_.clear();
        // A shelf holds one kind of work that can launch at the same time,
        // in order of remaining work. Its first member with room is its
        // best, unless delays may differ. Then weigh several.
        const Count width=window_.certain()?1U:attention;
        for (Count shelf=0U;shelf<shelf_count;++shelf) {
            if (shelves_[shelf].empty()) continue;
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
    Tick lead_{unlimited};
    Dates floor_{};
    std::vector<Dates> path_{};
    std::vector<Dates> early_{};
    Residency storage_{};
    Reserve reserve_{};
    std::vector<ReadyRow> rows_{};
    std::vector<Dates> dates_{};
    std::vector<Tick> remaining_{};
    std::vector<Node> nodes_{};
    std::vector<Key> keys_{};
    std::vector<Count> ranks_{};
    std::vector<Waiting> waiting_{};
    std::vector<Choice> choices_{};
    std::array<Shelf,shelf_count> shelves_{};
    std::array<Look,shelf_count> looks_{};
};

// Builds a sequence site by site. Whatever becomes ready and needs no more
// storage than it frees goes at once, so an ordered effect that forces many
// strands to start does not leave them all open.
class Sinking final {
public:
    explicit Sinking(const Window& window) : window_(window),missing_(window.size(),0U),
        holders_(window.values(),0U),placed_(window.size(),0U) {
        const Count n=window.size();
        order_.reserve(n);
        for (Count v=0U;v<window.values();++v) holders_[v]=window.holders(v);
        for (Count i=0U;i<n;++i)
            for (const Read& read : window.reads(i)) missing_[i]+=static_cast<Count>(read.value<n);
    }
    [[nodiscard]] bool placed(const Count site) const noexcept { return placed_[site]!=0U; }
    void place(const Count first) {
        ready_.push_back(first);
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
    [[nodiscard]] std::vector<Count> finish() {
        if (order_.size()!=window_.size()) throw std::logic_error("window has a site without a goal");
        return std::move(order_);
    }
private:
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
    std::vector<Count> missing_{};
    std::vector<Count> holders_{};
    std::vector<unsigned char> placed_{};
    std::vector<Count> ready_{};
    std::vector<Count> order_{};
};

// Finish one result before starting the next: a sequence that holds few
// values. Each goal is a site whose value nothing in the window holds.
// Sources are taken in order of the storage they need, greatest first,
// which is minimal for a tree (Sethi and Ullman). Goals keep their order.
[[nodiscard]] std::vector<Count> depth_first(const Window& window) {
    const Count n=window.size();
    std::vector<Count> need(n,1U);
    std::vector<Count> sources{};
    std::vector<Count> sources_end(n);
    sources.reserve(window.edges());
    // A store waits for every earlier load. Finish what each load feeds
    // before the store, as far as that work does not itself need the store,
    // so only values that must cross it stay open.
    std::vector<Count> level(n,0U);
    std::vector<Count> apex(n);
    for (Count i=0U;i<n;++i) {
        for (const Read& read : window.reads(i)) {
            if (read.value>=n) continue;
            const Count passed=static_cast<Count>(window.bank(read.value)==Bank::none);
            level[i]=std::max(level[i],level[read.value]+passed);
        }
    }
    for (Count end=n;end>0U;--end) {
        const Count i=end-1U;
        apex[i]=i;
        if (window.holders(i)!=1U || window.kept(i)) continue;
        for (const Reader& reader : window.readers(i)) {
            if (!reader.holds || level[reader.site]!=level[i] || window.bank(reader.site)==Bank::none) continue;
            apex[i]=apex[reader.site];
        }
    }
    for (Count i=0U;i<n;++i) {
        const Count first=static_cast<Count>(sources.size());
        // Effects come before values, so a value is not held across them.
        for (const Read& read : window.reads(i))
            if (read.value<n && !read.holds) sources.push_back(apex[read.value]);
        const Count data=static_cast<Count>(sources.size());
        for (const Read& read : window.reads(i)) {
            if (read.value>=n || !read.holds) continue;
            Count at=static_cast<Count>(sources.size());
            sources.push_back(read.value);
            while (at>data && need[sources[at-1U]]<need[read.value]) {
                sources[at]=sources[at-1U];
                --at;
            }
            sources[at]=read.value;
        }
        Count held=0U;
        for (Count k=data;k<sources.size();++k) {
            need[i]=std::max(need[i],need[sources[k]]+held);
            ++held;
        }
        sources_end[i]=static_cast<Count>(sources.size());
        if (data==first && data==sources.size()) need[i]=1U;
    }
    Sinking sinking(window);
    struct Step { Count site{}; Count next{}; };
    std::vector<Step> stack{};
    for (Count goal=0U;goal<n;++goal) {
        if (window.holders(goal) || sinking.placed(goal)) continue;
        stack.push_back(Step{goal,goal?sources_end[goal-1U]:0U});
        while (!stack.empty()) {
            Step& top=stack.back();
            while (top.next<sources_end[top.site] && sinking.placed(sources[top.next])) ++top.next;
            if (sinking.placed(top.site)) {
                stack.pop_back();
                continue;
            }
            if (top.next==sources_end[top.site]) {
                const Count site=top.site;
                stack.pop_back();
                sinking.place(site);
                continue;
            }
            const Count source=sources[top.next];
            ++top.next;
            stack.push_back(Step{source,source?sources_end[source-1U]:0U});
        }
    }
    std::vector<Count> order=sinking.finish();
    return order;
}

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

class Search final {
public:
    Search(const Window& window,const Budget limits,const bool relief) :
        window_(window),limits_(limits),solver_(window),relief_(relief) {}

    void run(const Grain grain,Audit& audit) {
        const Count n=window_.size();
        std::vector<Count> sequence(n);
        for (Count i=0U;i<n;++i) sequence[i]=i;
        solver_.walk(sequence,incoming_);
        ++audit.passes;
        best_.trace=incoming_;
        cap_=ceiling(Pressure{},limits_);
        if (settled()) return;
        // The longest wait anything here can cause and has a bound. Four of
        // them leave room to keep several strands in flight.
        Tick longest=1U;
        for (Count i=0U;i<n;++i) {
            const dispatch::Service& service=window_.service(i);
            const Tick known=Tick{service.minimum}+(window_.endless(i)?0U:service.padding);
            longest=std::max(longest,known);
        }
        leads_={unlimited,longest,4U*longest};
        // First by single sites, over the incoming order and over the one
        // that holds the least.
        const Blocks given=Blocks::singles(window_,sequence);
        const Blocks deep=Blocks::singles(window_,depth_first(window_));
        round(given,Source::site,audit);
        round(deep,Source::site,audit);
        if (!fits(best_.trace.peak,limits_)) {
            // Neither base fits. Hold no more than the one that holds less,
            // and if that finds nothing, no more than the incoming order.
            const Pressure crest=ceiling(solver_.crest(deep),limits_);
            const Pressure old=ceiling(incoming_.peak,limits_);
            if (within(crest,old)) {
                cap_=crest;
                round(deep,Source::site,audit);
            }
            if (best_.source==Source::incoming) {
                cap_=old;
                round(given,Source::site,audit);
            }
            cap_=ceiling(best_.trace.peak,limits_);
        }
        if (grain==Grain::site || best_.source==Source::incoming) return;
        // Then by blocks of the best order so far. Its waits are the ones
        // left to fill. Whole strands carry their waits along. When they no
        // longer help, cut at each remaining wait and try once more.
        Tick patience=unlimited;
        for (Count level=1U;level<=maximum_levels && !settled();++level) {
            const Trace base=best_.trace;
            const Tick before=score(base);
            if (grain==Grain::repeated) round(Blocks::singles(window_,base.order),Source::site,audit);
            else {
                const Blocks blocks=Blocks::cut(window_,base.order,base.launches,patience);
                audit.blocks+=blocks.size();
                round(blocks,Source::block,audit);
            }
            if (score(best_.trace)<before) {
                audit.levels=std::max(audit.levels,level);
                continue;
            }
            if (grain==Grain::repeated || patience!=unlimited) break;
            patience=1U;
        }
    }
    [[nodiscard]] const Best& best() const noexcept { return best_; }
    [[nodiscard]] const Trace& incoming() const noexcept { return incoming_; }

private:
    // What the work after an open end can observe: when each kind of site
    // could launch next, when memory settles and when each value arrives.
    struct Exit {
        std::array<Dates,3> lanes{};
        Dates stored{};
        Dates accessed{};
    };
    static void raise(Dates& date,const Dates to) noexcept {
        date.minimum=std::max(date.minimum,to.minimum);
        date.padded=std::max(date.padded,to.padded);
    }
    [[nodiscard]] static bool after(const Dates a,const Dates b) noexcept {
        const bool result=a.minimum>b.minimum || a.padded>b.padded;
        return result;
    }
    [[nodiscard]] Exit leave(const Trace& trace,std::vector<Dates>& dates) const {
        const Count n=window_.size();
        dates.resize(n);
        Exit exit{};
        std::array<Dates,3> used{};
        const Dates end=trace.launches.back();
        for (Count k=0U;k<n;++k) {
            const dispatch::Service& service=window_.service(trace.order[k]);
            const Dates at=trace.launches[k];
            const Dates done{at.minimum+service.minimum,at.padded+service.minimum+service.padding};
            dates[trace.order[k]]=done;
            const std::size_t lane=static_cast<std::size_t>(service.lane);
            const Dates same{static_cast<Tick>(at.minimum==end.minimum),static_cast<Tick>(at.padded==end.padded)};
            used[0].minimum+=same.minimum;
            used[0].padded+=same.padded;
            if (lane) {
                used[lane].minimum+=same.minimum;
                used[lane].padded+=same.padded;
            }
            if (service.lane!=dispatch::Lane::memory) continue;
            raise(exit.accessed,done);
            if (window_.bank(trace.order[k])==Bank::none) raise(exit.stored,done);
        }
        const std::array<Count,3> width{limits_.issue,limits_.memory,1U};
        for (std::size_t lane=0U;lane<3U;++lane) {
            const bool full=used[0].minimum==limits_.issue || used[lane].minimum==width[lane];
            const bool slow=used[0].padded==limits_.issue || used[lane].padded==width[lane];
            exit.lanes[lane]=Dates{end.minimum+static_cast<Tick>(full),end.padded+static_cast<Tick>(slow)};
        }
        return exit;
    }
    static void add(Tick& sum,const Dates date) noexcept { sum+=date.minimum+date.padded; }
    // How the candidate's exits compare with the incoming ones. Later if
    // any is, whatever the others gain. Total orders two that are not.
    struct Exits { bool later{}; bool earlier{}; Tick total{}; };
    [[nodiscard]] Exits leaving() {
        Exits result{};
        if (window_.drained()) return result;
        const Exit old=leave(incoming_,old_dates_);
        const Exit now=leave(candidate_,new_dates_);
        result.later=after(now.stored,old.stored) || after(now.accessed,old.accessed);
        for (std::size_t lane=0U;lane<3U;++lane) result.later|=after(now.lanes[lane],old.lanes[lane]);
        for (Count i=0U;i<window_.size();++i) {
            if (!window_.kept(i)) continue;
            result.later|=after(new_dates_[i],old_dates_[i]);
            result.earlier|=after(old_dates_[i],new_dates_[i]);
            add(result.total,new_dates_[i]);
        }
        return result;
    }

    // At the bound on both clocks and within the budget. Stop at once, even
    // if fewer registers or an earlier exit might still be found.
    [[nodiscard]] bool settled() const noexcept {
        const Dates floor=solver_.floor();
        const Dates finish=best_.trace.finish;
        const bool result=finish.minimum==floor.minimum && finish.padded==floor.padded &&
                          fits(best_.trace.peak,limits_);
        return result;
    }
    void round(const Blocks& blocks,const Source source,Audit& audit) {
        for (const Tick lead : leads_) {
            if (settled()) return;
            // A base over the cap promises nothing about its descendants.
            if (!solver_.arrange(blocks,cap_,lead,candidate_)) return;
            ++audit.passes;
            audit.overruns+=static_cast<Count>(!within(candidate_.peak,cap_));
            consider(source);
        }
    }
    [[nodiscard]] bool better(const Exits& exits) const {
        const Claim before=claim(incoming_.finish,window_.bounded(),incoming_.peak);
        const Claim after=claim(candidate_.finish,window_.bounded(),candidate_.peak);
        const bool unreal=fits(candidate_.peak,limits_) && !fits(incoming_.peak,limits_);
        if (unreal && relief_) return improves(before,after,limits_);
        // The exits of an order that fits are as real as its finish.
        if (exits.later || candidate_.finish.minimum>incoming_.finish.minimum ||
            candidate_.finish.padded>incoming_.finish.padded) return false;
        if (improves(before,after,limits_)) return true;
        const bool result=exits.earlier && !worsens(before,after,limits_);
        return result;
    }
    void consider(const Source source) {
        const Exits exits=leaving();
        if (!better(exits)) return;
        // Least excess, then time, then the exits, then registers.
        const std::array<Tick,4> now{excess(candidate_.peak,limits_),score(candidate_),exits.total,
                                     Tick{candidate_.peak.integer}+candidate_.peak.vector};
        if (best_.source!=Source::incoming && !(now<held_)) return;
        held_=now;
        std::swap(best_.trace,candidate_);
        best_.source=source;
    }

    const Window& window_;
    Budget limits_{};
    Solver solver_;
    Pressure cap_{};
    std::array<Tick,3> leads_{};
    Trace incoming_{};
    Trace candidate_{};
    Best best_{};
    std::vector<Dates> old_dates_{};
    std::vector<Dates> new_dates_{};
    std::array<Tick,4> held_{};
    bool relief_{};
};

[[nodiscard]] Tape stretched(const Tape& tape,const Architecture architecture,
                             const std::span<const Bound> services) {
    Tape result=tape;
    const Tick unknown=probe(tape,architecture,services);
    for (Count i=0U;i<result.code.size();++i) {
        const std::optional<Tick> highest=services[i].upper();
        result.code[i].charge=highest?*highest:services[i].lower()+unknown;
    }
    return result;
}

[[nodiscard]] Claim quote(const Tape& tape,const Encoder& model,const Architecture architecture,
                          const std::span<const Bound> services) {
    const Summary summary=model.summary();
    bool bounded=summary.work.unknown_calls==0U;
    Tick stretch=summary.finish;
    if (!services.empty()) {
        for (const Bound& service : services) bounded&=service.bounded();
        const Encoder slow(stretched(tape,architecture,services),architecture);
        stretch=slow.summary().finish;
    }
    const Claim result=claim(Dates{summary.finish,stretch},bounded,summary.peak);
    return result;
}
} // namespace

Claim price(const Tape& tape,const Architecture architecture,const std::span<const Bound> services) {
    const Encoder model(tape,architecture);
    return quote(tape,model,architecture,services);
}

std::vector<Site> plan(const Tape& tape,const Encoder& baseline,const Architecture architecture,
                       const std::span<const Bound> services,const Grain grain,Audit& audit,
                       const bool relief) {
    const Count n=static_cast<Count>(tape.code.size());
    const Budget limits=budget(architecture);
    Frame frame(tape,architecture,services);
    std::optional<Encoder> late{};
    if (!services.empty()) late.emplace(stretched(tape,architecture,services),architecture);
    const Encoder& slow=late?*late:baseline;
    std::vector<Site> order{};
    Count at=0U;
    while (at<n) {
        const Count first=at;
        while (at<n && !fence(tape.code[at].kind)) ++at;
        if (at-first>1U) {
            ++audit.windows;
            audit.sites+=at-first;
            std::optional<Window> window{};
            try {
                window.emplace(tape,baseline,slow,architecture,frame,Range{first,at},services);
            } catch (const std::length_error&) {
                ++audit.refused;
            }
            if (window) {
                Search search(*window,limits,relief);
                search.run(grain,audit);
                const Best& best=search.best();
                const bool over=!fits(search.incoming().peak,limits);
                audit.over+=static_cast<Count>(over);
                audit.relieved+=static_cast<Count>(over && fits(best.trace.peak,limits));
                if (best.source!=Source::incoming) {
                    if (order.empty()) {
                        order.resize(n);
                        for (Count i=0U;i<n;++i) order[i]=Site{i};
                    }
                    for (Count k=0U;k<at-first;++k) order[first+k]=Site{first+best.trace.order[k]};
                    audit.by_site+=static_cast<Count>(best.source==Source::site);
                    audit.by_block+=static_cast<Count>(best.source==Source::block);
                }
            }
        }
        if (at<n) ++at;
    }
    return order;
}

Proposal propose(const Tape& tape,const Architecture architecture,const Grain grain,
                 const std::span<const Bound> services) {
    const Encoder baseline(tape,architecture);
    const Claim before=quote(tape,baseline,architecture,services);
    const Budget limits=budget(architecture);
    Proposal result{{},before,before};
    // A window may finish later in order to fit. If another one still does
    // not, the tape as a whole gains nothing it may be slower for. Then
    // plan once more with no window finishing later.
    for (const bool relief : {true,false}) {
        result.audit=Audit{};
        std::vector<Site> order=plan(tape,baseline,architecture,services,grain,result.audit,relief);
        if (order.empty()) break;
        const Tape next=rearranged(tape,order);
        std::vector<Bound> moved{};
        if (!services.empty()) {
            moved.reserve(services.size());
            for (const Site from : order) moved.push_back(services[from.index]);
        }
        const Encoder model(next,architecture);
        const Claim after=quote(next,model,architecture,moved);
        if (!improves(before,after,limits)) continue;
        bool later=false;
        if (fits(before.peak,limits) || !fits(after.peak,limits)) {
            later=exits_later(tape,baseline,model,order);
            if (!services.empty()) {
                const Encoder old(stretched(tape,architecture,services),architecture);
                const Encoder slow(stretched(next,architecture,moved),architecture);
                later|=exits_later(tape,old,slow,order);
            }
            later|=after.stretch>before.stretch;
        }
        if (later) continue;
        result.after=after;
        result.order=std::move(order);
        break;
    }
    return result;
}

bool exits_later(const Tape& tape,const Encoder& before,const Encoder& after,
                 const std::span<const Site> order) {
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count n=static_cast<Count>(tape.code.size());
    if (order.size()!=n) throw std::invalid_argument("order extent");
    std::vector<Count> place(n);
    for (Count k=0U;k<n;++k) place[order[k].index]=k;
    // Open ends before each site. A read whose producer has a smaller
    // count takes its value across one.
    std::vector<Count> ends(n+1U,0U);
    for (Count i=0U;i<n;++i) {
        const Kind kind=tape.code[i].kind;
        const bool open=kind==Kind::branch || kind==Kind::marker;
        ends[i+1U]=ends[i]+static_cast<Count>(open);
        if (open && after.at(Site{place[i]}).finish>before.at(Site{i}).finish) return true;
        for (Count k=i?tape.code[i-1U].inputs_end:0U;k<tape.code[i].inputs_end;++k) {
            const Count id=tape.operands[k].id;
            if (id==constant.id || id<args) continue;
            const Count from=id-args;
            if (ends[i]==ends[from+1U]) continue;
            if (after.at(Site{place[from]}).finish>before.at(Site{from}).finish) return true;
        }
    }
    return false;
}

Tape rearranged(const Tape& tape,const std::span<const Site> order) {
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count n=static_cast<Count>(tape.code.size());
    if (order.size()!=n) throw std::invalid_argument("order extent");
    std::vector<Count> name(n,none);
    Tape result{};
    result.parameters=tape.parameters;
    result.code.reserve(n);
    result.operands.reserve(tape.operands.size());
    result.exports=tape.exports;
    for (Count k=0U;k<n;++k) {
        const Count from=order[k].index;
        if (from>=n || name[from]!=none) throw std::invalid_argument("not a permutation");
        Operation op=tape.code[from];
        for (Count j=from?tape.code[from-1U].inputs_end:0U;j<op.inputs_end;++j) {
            Value value=tape.operands[j];
            if (value.id!=constant.id && value.id>=args) {
                if (name[value.id-args]==none) throw std::invalid_argument("read before its producer");
                value.id=args+name[value.id-args];
            }
            result.operands.push_back(value);
        }
        op.inputs_end=static_cast<Count>(result.operands.size());
        result.code.push_back(op);
        name[from]=k;
    }
    for (Value& value : result.exports)
        if (value.id>=args) value.id=args+name[value.id-args];
    return result;
}
} // namespace stx_priroda::stalls