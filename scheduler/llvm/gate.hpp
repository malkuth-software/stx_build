#pragma once
#include <stx_priroda/order.hpp>
#include <stx_priroda/residency.hpp>
#include <array>
#include <span>
#include <stdexcept>
#include <vector>

// The one place where an order is priced, proposed and judged. The IR
// windows and the machine regions describe their graphs to it, and both
// commit only what it approves.
namespace stx_gate {
using stx_priroda::Architecture;
using stx_priroda::Bank;
using stx_priroda::Budget;
using stx_priroda::Count;
using stx_priroda::Pressure;
using stx_priroda::Site;
using stx_priroda::Tick;
using stx_priroda::dispatch::Dates;
using stx_priroda::dispatch::ReadyRow;
using stx_priroda::dispatch::Residency;
using stx_priroda::dispatch::Service;
using stx_priroda::dispatch::Version;
constexpr Count absent=0xffffffffU;

// finish.minimum is the lower cost of a window and finish.padded is its
// upper cost. The peak counts live values in each register bank.
// Work is the number of instructions run on the way there.
struct Price {
    Dates finish{};
    Pressure peak{};
    Tick work{};
    // Values that found no register. Each costs a save and a reload.
    Tick evictions{};
    // How often an access comes back to a line after another was touched,
    // as far as the lines are known. The first visit to a line is free,
    // since no order avoids it. Never a statement about what a cache holds.
    Tick returns{};
};
// The most one eviction takes on the line: a save, and a reload that
// something may wait for. The least is their two places.
constexpr Dates eviction{2U,6U};
// Of the values live across a call, how many exceed what the called
// function has to preserve. The published budgets do not price this.
[[nodiscard]] Tick evicted_by_call(Architecture machine,const Pressure& across) noexcept;
// One piece after another, with nothing overlapping.
void append(Price& total,const Price& next) noexcept;

// What it costs to leave a window at one of its exits. Delivered is when
// the latest result wanted there has arrived and the work that still needs
// it is done. It is judged like the finish, but is no part of the window's
// own ticks.
struct Exit {
    Dates finish{};
    Dates delivered{};
    Tick work{};
};

// What moved relative to the order being replaced, for the report. Live
// values rise and fall by their excess over the budget in either bank.
struct Movement {
    bool lower_rose{};
    bool upper_rose{};
    bool live_rose{};
    bool lower_fell{};
    bool upper_fell{};
    bool live_fell{};
    bool work_rose{};
    bool work_fell{};
    bool evictions_rose{};
    bool evictions_fell{};
};

enum class Verdict : std::uint8_t { improved, equal, rejected };

// bounded is false when something inside has no known upper cost. Then the
// padded finish carries a stated long delay in its place. It still may not
// rise, but its fall is no evidence of an improvement.
[[nodiscard]] Movement compare(const Price& before,const Price& after,
                               const Budget& limits,bool bounded) noexcept;
// Rules 1 and 2. A value beyond the budget is charged as an eviction, and
// then the times decide. Neither may rise. The engine's improves() makes
// the comparison, with the peaks cut to the budget because what lies beyond
// it is already in the times. Relief is for the published budgets only,
// where an order that fits replaces one that does not whatever its time.
// A return to a line costs less than any tick, so it decides only between
// orders that are otherwise equal. Orders equal in that too are equal.
// An order that runs more instructions on some way out is refused whatever
// it gains, and one that runs fewer at the same price is better. Only a
// study may lift that.
[[nodiscard]] Verdict judge(const Price& before,const Price& after,const Budget& limits,
                            bool bounded,bool relief);
// Several exits together: none may be worse, and one has to be better.
[[nodiscard]] Verdict both(Verdict a,Verdict b) noexcept;
// Every cost that moved on either side moved in the whole.
void merge(Movement& whole,const Movement& part) noexcept;

// before and proposed are the costs at the last exit. movement covers every
// exit, so an improved verdict means that no exit got later. proposed is
// the best order found, or the first one tried if none won.
struct Decision {
    Price before{};
    Price proposed{};
    Movement movement{};
    Verdict verdict{Verdict::equal};
    bool bounded{true};
    bool same_order{true};
    bool by_picker{};
    // The order kept was found by bringing accesses to one line together.
    bool gathered{};
    Count choices{};
    // Links given, and of them those apart in the incoming order and in
    // the order kept.
    Count links{};
    Count apart_before{};
    Count apart_kept{};
};

// The headroom measurement of one phase. Every window with at least two
// sites is counted once, in exactly one of improved, equal and rejected.
// Single-site windows have one possible order and are listed apart. The
// padded sums leave out windows whose upper cost is unknown.
struct Record {
    Tick windows{};
    Tick improved{};
    Tick equal{};
    Tick rejected{};
    Tick same_order{};
    Tick relieved{};
    // Wins where the picker's order was kept.
    Tick by_picker{};
    Tick unbounded{};
    Tick rejected_lower{};
    Tick rejected_upper{};
    Tick rejected_live{};
    Tick rejected_work{};
    // Wins where some way out now runs fewer instructions.
    Tick less_work{};
    Tick rejected_evictions{};
    Tick gathered{};
    // Values without a register, and returns to a line, over all windows.
    Tick evictions_before{};
    Tick evictions_committed{};
    Tick returns_before{};
    Tick returns_committed{};
    // Wins where a finish rose, because live values came back within the
    // budget or fewer were evicted, and the ticks that added.
    Tick restored{};
    Dates restored_cost{};
    Dates before{};
    Dates proposed{};
    Dates committed{};
    Tick singles{};
    Dates single{};
    Tick links{};
    Tick apart_before{};
    Tick apart_kept{};

    void note(const Decision& decision) noexcept;
    void note_single(Dates cost) noexcept;
};

// Who proposes the order.
enum class Source : std::uint8_t {
    picker,  // One pass over the live ready queue.
    planner, // The engine's search over the whole window.
    slide    // Placed backwards from the exit, then improved by sliding.
};

// One position of the line the slide kept: the live values there and the
// ones beyond the budget, the wait nothing covers just before it, its
// pressure score and the moves tried around it.
struct Point {
    Count live{};
    Count over{};
    Tick wait{};
    Count score{};
    Count tries{};
};

// What the eager buncher may bind into one car, in order of value. A copy
// beside the instruction its weak edge names, or beside its call, so that
// it can vanish; two accesses that become one LDP or STP; a SUB beside the
// CMP of the same operands; a pair LLVM marks for macro-fusion, which is
// adjacency only and never free.
enum class Car : std::uint8_t { copy, pair, subs, fusion };

struct BunchReport {
    std::array<Count,4> offered{};
    std::array<Count,4> bound{};
    std::array<Count,4> refused_taken{};
    std::array<Count,4> refused_size{};
    std::array<Count,4> refused_order{};
    std::array<Count,4> refused_cycle{};
    Count cars{};
    Count members{};
    // Bound copies priced as vanishing: the second of their car.
    Count vanishing{};
};

// What the slide spent and found, for the study output.
struct SlideReport {
    Count budget{};
    Count attempts{};
    Count accepted{};
    // Attempts around positions whose score is at least the hot mark, and
    // the rest.
    Count hot{};
    Count cold{};
    // The slide's own price of the backwards placement and of its result.
    Tick start{};
    Tick finish{};
    bool even{};
};

// What a planner does with a route that breaks an edge it was given. It
// must not return: the compiler stops, as LLVM's report_fatal_error does.
// If it returns anyway the process aborts.
using Refusal=void (*)(const char* reason);
// The default: throws IllegalRoute.
void refuse_by_throwing(const char* reason);
class IllegalRoute final : public std::logic_error {
public:
    explicit IllegalRoute(const char* reason) : std::logic_error(reason) {}
};

// Workspace for one window at a time, reused across windows. Describe in
// this order: begin, the service of every row, then values and edges.
// settle() closes the description.
// The route it leaves is the proposal only if the proposal improved.
class Planner final {
public:
    explicit Planner(Source source,Refusal refusal=refuse_by_throwing) : source_(source),refusal_(refusal) {}
    // operands bounds the number of reads and values together.
    void begin(Architecture target,Count sites,Count operands);
    // Values that pass through the window and are not named in it. They
    // occupy registers all the way. Call it before the first value.
    void carried(const Pressure& through);
    [[nodiscard]] Service& service(Site site) noexcept { return rows_[site.index].service; }

    // Values, in incoming order, each instruction's reads before its
    // definitions. A retained value is wanted after the window.
    [[nodiscard]] Version incoming(Bank bank);
    [[nodiscard]] Version define(Site site,Bank bank);
    void read(Site site,Version value);
    void retain(Version value);

    // A dependence. Completion edges also carry the producer's delay.
    // Returns false, and records nothing, if the incoming order breaks it.
    [[nodiscard]] bool require(Site from,Site to,bool completion);
    // A call: it starts after everything issued before it has finished,
    // and nothing after it starts before it returns. Costs add in sequence.
    void drain(Site site) noexcept;
    // A branch: nothing after it starts until it is resolved, but earlier
    // work may still be running. The caller adds the edges that keep work
    // from sinking below it, and from rising above it without a proof.
    void branch(Site site) noexcept;
    // The block a site came from, numbered along the path. The exit of a
    // block waits for its own work and all earlier work. Work that rose
    // from a later block costs the exit its issue slots and nothing else.
    // Work that sank below a branch is no longer part of that exit.
    void home(Site site,Count block);
    // The path may end in blocks that hold none of the sites yet.
    void blocks(Count count);
    // The work behind one exit still needs demand ticks after this result.
    // A result that is retained, or whose service names a demand, is wanted
    // at the last exit without being asked for here.
    void want(Site site,Count exit,Count demand);
    // A site with no known upper cost. Its row gives the known part.
    void unbounded(Site site) noexcept;
    // Second belongs directly after first, as two accesses that LLVM
    // clusters to become one paired access. Where the edges allow it the
    // engine keeps them adjacent, in this order. merges says the pair is
    // then one instruction: the second takes no place on the line and no
    // work. A site is first of one link at most and second of one at most.
    // Returns false, and records nothing, for a link that breaks that or
    // links a site to itself.
    [[nodiscard]] bool link(Site first,Site second,bool merges);
    // The access touches this line of memory. Lines are numbered by the
    // caller, and only accesses known to share one share a number.
    // Numbers count up from zero.
    void line(Site site,Count number);
    // LLVM would keep before ahead of after so that a copy can vanish. The
    // slide charges one move where an order breaks it.
    void weak(Site before,Site after);
    // A copy from a physical register (top) or into one: placed at its end
    // of the region and never slid.
    void end(Site site,bool top);
    // A pair the buncher may bind, second directly after first. vanishes
    // says the second then takes no instruction. Without bunching the
    // machine stage links clusters directly, as before.
    void offer(Site first,Site second,Car kind,bool vanishes);
    [[nodiscard]] bool bunching() const noexcept { return bunching_; }
    [[nodiscard]] const BunchReport& bunch_report() const noexcept { return bunch_report_; }

    // Before it returns an improved verdict, the kept route is checked
    // against every edge given by require(), whoever proposed it.
    [[nodiscard]] Decision settle();
    // That check: a permutation of the sites in which every edge points
    // forward. Linear in sites and edges. Calls the refusal otherwise.
    void check(std::span<const Count> order);
    // Only the incoming order, for a cost that is not being rearranged.
    [[nodiscard]] Price present();
    // Any complete legal order of the window last described.
    [[nodiscard]] Price price(std::span<const Count> order);
    // Costs at each exit: of the incoming order, and of the order kept.
    [[nodiscard]] std::span<const Exit> exits_before() const & noexcept { return before_; }
    std::span<const Exit> exits_before() const && =delete;
    [[nodiscard]] std::span<const Exit> exits_kept() const & noexcept { return best_exits_; }
    std::span<const Exit> exits_kept() const && =delete;
    // Costs at each exit of the order priced last.
    [[nodiscard]] std::span<const Exit> exits() const & noexcept { return exits_; }
    std::span<const Exit> exits() const && =delete;
    // From a site's start to the end of everything that waits for it in the
    // window. The padded end includes the demand beyond the window. Valid
    // once settled.
    [[nodiscard]] Dates tail(Site site) const noexcept { return rows_[site.index].tail; }
    // Register-ticks held by the order priced last.
    [[nodiscard]] stx_priroda::dispatch::Holding holding() const noexcept { return ledger_.cost(); }
    [[nodiscard]] std::span<const Count> route() const & noexcept { return route_; }
    std::span<const Count> route() const && =delete;
    // The slide's line and its spending, valid once settled by a slide.
    [[nodiscard]] std::span<const Point> profile() const & noexcept { return profile_; }
    std::span<const Point> profile() const && =delete;
    [[nodiscard]] const SlideReport& slide_report() const noexcept { return report_; }
private:
    struct Node {
        Count head{absent};
        Count dependencies{};
        Count waiting{};
        // The site this one belongs directly after, and whether the two
        // are then one instruction.
        Count follows{absent};
        bool joins{};
        // The site that belongs directly after this one.
        Count next{absent};
        Count line{absent};
        Count home{};
        Count wants{absent};
        bool drains{};
        bool branches{};
        bool endless{};
        // 1 for a copy from a physical register, 2 for one into one.
        unsigned char end{};
    };
    // Who made each version, as the engine numbers values. One result per
    // site has a register there. The others only order their readers.
    struct Name {
        Count value{};
        Bank bank{};
        bool holds{};
        bool kept{};
    };
    struct Want {
        Count exit{};
        Count demand{};
        Count next{};
    };
    struct Edge {
        Count target{};
        Count next{};
        bool completion{};
    };
    struct Offer {
        stx_priroda::dispatch::Priority priority{};
        Count home{};
    };
    // What the current tick already holds.
    struct Tock {
        Tick at{};
        Count used{};
    };
    const Source source_;
    const Refusal refusal_;
    // Each site's place in the route being checked.
    std::vector<Count> places_{};
    std::vector<Name> names_{};
    std::vector<Count> results_{};
    std::vector<stx_priroda::stalls::Edge> reads_{};
    std::vector<stx_priroda::stalls::Row> plan_rows_{};
    std::vector<stx_priroda::stalls::LiveIn> live_in_{};
    std::vector<stx_priroda::stalls::LiveOut> live_out_{};
    std::vector<stx_priroda::stalls::Link> links_{};
    std::vector<ReadyRow> rows_{};
    std::vector<Node> nodes_{};
    std::vector<Edge> edges_{};
    std::vector<Count> ready_{};
    std::vector<Count> route_{};
    std::vector<Count> best_{};
    std::vector<Want> wants_{};
    std::vector<Exit> exits_{};
    std::vector<Exit> before_{};
    std::vector<Exit> best_exits_{};
    // Branches the order being priced has passed, the values its calls
    // evict, its returns to a line, the line it was at last and the lines
    // it has touched.
    Count passed_{};
    Tick evicted_{};
    Tick returns_{};
    Count line_{absent};
    // The site issued last, which a joining site needs beside it.
    Count last_{absent};
    std::vector<unsigned char> touched_{};
    Count operands_{};
    Pressure through_{};
    std::vector<Count> trial_{};
    // The slide's description and workspace.
    struct Prefer {
        Count before{};
        Count after{};
    };
    std::vector<Prefer> prefer_{};
    std::vector<Count> pending_{};
    std::vector<Count> pred_start_{};
    std::vector<Count> pred_list_{};
    std::vector<Count> stack_{};
    std::vector<Count> top_{};
    std::vector<Count> bottom_{};
    std::vector<Count> fresh_{};
    std::vector<unsigned char> placed_{};
    std::vector<unsigned char> tried_{};
    std::vector<Count> position_{};
    std::vector<Tick> launch_{};
    std::vector<Pressure> live_{};
    std::vector<Point> profile_{};
    SlideReport report_{};
    bool tracing_{};
    struct Bind {
        Count first{};
        Count second{};
        Car kind{};
        bool vanishes{};
    };
    std::vector<Bind> offers_{};
    std::vector<Count> units_{};
    std::vector<Count> trial_units_{};
    std::vector<Count> unit_at_{};
    BunchReport bunch_report_{};
    bool bunching_{};
    // described_ is never issued from, so each order starts from the same
    // values. ledger_ is the working copy of the order being priced.
    Residency described_{};
    Residency ledger_{};
    Dates barrier_{};
    Architecture target_{};
    bool holds_{};
    Count homes_{1U};
    bool bounded_{true};
    bool started_{};

    void follow(stx_priroda::dispatch::Ready& clock) const noexcept;
    void arrive(stx_priroda::dispatch::Ready& clock,Site site) const noexcept;
    void issue(stx_priroda::dispatch::Ready& clock,Site site) noexcept;
    void restart();
    [[nodiscard]] Price total();
    [[nodiscard]] Movement against(const Price& before,std::span<const Exit> exits,
                                   const Price& after) const;
    [[nodiscard]] Verdict weigh(const Price& before,std::span<const Exit> exits,
                                const Price& after) const;
    void stand_in();
    void want_last();

    void sort_reads();
    // Tries to move an access up beside the last one to the same line.
    [[nodiscard]] bool gather(Price& best);
    [[nodiscard]] bool passes(Count site,std::size_t from,std::size_t to) const noexcept;
    // Linked sites apart in an order.
    [[nodiscard]] Count apart(std::span<const Count> order);
    [[nodiscard]] Count apart_incoming() const noexcept;
    // Whether the trial order's places k and k+1 hold a linked pair.
    [[nodiscard]] bool bound(std::size_t k) const noexcept;
    void use(Version value);
    // Asks the engine. Leaves the incoming order if it finds nothing. With
    // relief it may offer an order that fits the budget and takes longer.
    void plan(bool relief);
    // Backwards from the exit: the last consumer first, each instruction as
    // late as its readers allow, copies into physical registers last and
    // copies from them first. Then slides, and leaves the result in route_.
    void slide();
    void backwards();
    struct Score {
        Tick main{};
        Tick padded{};
    };
    [[nodiscard]] Score score(std::span<const Count> order);
    // a costs less; on an exact tie the current order stays.
    [[nodiscard]] static bool lower(const Score& a,const Score& b) noexcept {
        if (a.main!=b.main) return a.main<b.main;
        return a.padded<b.padded;
    }
    void trace_profile(std::span<const Count> order);
    [[nodiscard]] bool depends(Count from,Count to) const noexcept;
    [[nodiscard]] bool unit_depends(Count from,Count to) const noexcept;
    [[nodiscard]] bool fixed(Count unit) const noexcept;
    [[nodiscard]] bool movable(std::span<const Count> units,std::size_t at,std::size_t group,std::ptrdiff_t shift) const noexcept;
    void expand(std::span<const Count> units,std::vector<Count>& order) const;
    [[nodiscard]] Count head(Count site) const noexcept;
    [[nodiscard]] Count length(Count first) const noexcept;
    [[nodiscard]] bool contractible(Count last,Count first);
    void bunch();
    // The one place that asks for an order. Leaves a complete legal order
    // of the described window in route_ and adds its real choices. It reads
    // rows_, nodes_, edges_ and described_ and decides nothing about
    // whether the order is kept, so another engine can take its place.
    // The picker is asked twice about a window with several blocks. The
    // first time, work from a later block takes only slots that nothing
    // earlier can use.
    void ask(bool own_block_first,Count& choices);
    [[nodiscard]] Offer offer(const stx_priroda::dispatch::Ready& clock,Site site,Count previous) const noexcept;
    [[nodiscard]] static bool preferred(const Offer& a,const Offer& b,bool own_block_first) noexcept;
    [[nodiscard]] std::size_t choose(const stx_priroda::dispatch::Ready& clock,bool own_block_first,
                                     Count previous,std::size_t except) const noexcept;
    [[nodiscard]] std::size_t fill(const stx_priroda::dispatch::Ready& clock,bool own_block_first,
                                   Count previous,std::size_t chosen,Tock& tock) const noexcept;
};
} // namespace stx_gate
