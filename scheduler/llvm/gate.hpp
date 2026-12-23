#pragma once
#include <stx_priroda/residency.hpp>
#include <span>
#include <vector>

// The one place where an order is priced, proposed and judged. The IR
// windows and the machine regions describe their graphs to it, and both
// commit only what it approves.
namespace stx_gate {
using stx_priroda::Architecture;
using stx_priroda::Budget;
using stx_priroda::Count;
using stx_priroda::Pressure;
using stx_priroda::Site;
using stx_priroda::Tick;
using stx_priroda::dispatch::Dates;
using stx_priroda::dispatch::ReadyRow;
using stx_priroda::dispatch::Residency;
using stx_priroda::dispatch::Service;
constexpr Count absent=0xffffffffU;

// finish.minimum is the lower cost of a window and finish.padded is its
// upper cost. The peak counts live values in each register bank.
struct Price {
    Dates finish{};
    Pressure peak{};
};

// Relative to the order being replaced. A live-value rise is a peak above
// both the budget and the earlier peak. A live-value fall is a smaller
// excess over the budget, because a value within the budget costs nothing.
struct Movement {
    bool lower_rose{};
    bool upper_rose{};
    bool live_rose{};
    bool lower_fell{};
    bool upper_fell{};
    bool live_fell{};
};

enum class Verdict : std::uint8_t { improved, equal, rejected };

// bounded is false when something inside has no known upper cost. Then
// the padded clock covers only the known part. It still may not rise,
// but its fall is no evidence of an improvement.
[[nodiscard]] Movement compare(const Price& before,const Price& after,
                               const Budget& limits,bool bounded) noexcept;
[[nodiscard]] Verdict judge(const Movement& movement) noexcept;

struct Decision {
    Price before{};
    Price proposed{};
    Movement movement{};
    Verdict verdict{Verdict::equal};
    bool bounded{true};
    bool same_order{true};
    Count choices{};
};

// The headroom measurement of one phase. Every window with at least two
// sites is counted once, in exactly one of improved, equal and rejected.
// Single-site windows have one possible order and are listed apart.
struct Record {
    Tick windows{};
    Tick improved{};
    Tick equal{};
    Tick rejected{};
    Tick same_order{};
    Tick relieved{};
    Tick unbounded{};
    Tick rejected_lower{};
    Tick rejected_upper{};
    Tick rejected_live{};
    Dates before{};
    Dates proposed{};
    Dates committed{};
    Tick singles{};
    Dates single{};

    void note(const Decision& decision) noexcept;
    void note_single(Dates cost) noexcept;
};

// Workspace for one window at a time, reused across windows. Describe in
// this order: begin, the service of every row, every edge, then values()
// (reset, reads and definitions, exports). settle() closes the description.
// The route it leaves is the proposal only if the proposal improved.
class Planner final {
public:
    void begin(Architecture target,Count sites);
    [[nodiscard]] Service& service(Site site) noexcept { return rows_[site.index].service; }
    [[nodiscard]] Residency& values() & noexcept { return described_; }

    // A dependence. Completion edges also carry the producer's delay.
    // Returns false, and records nothing, if the incoming order breaks it.
    [[nodiscard]] bool require(Site from,Site to,bool completion);
    // A call: it starts after everything issued before it has finished,
    // and nothing after it starts before it returns. Costs add in sequence.
    void drain(Site site) noexcept;
    void unbounded() noexcept { bounded_=false; }
    void group(Site site,Count cluster) noexcept { nodes_[site.index].cluster=cluster; }

    [[nodiscard]] Decision settle();
    // Only the incoming order, for a cost that is not being rearranged.
    [[nodiscard]] Price incoming();
    // Any complete legal order of the window last described.
    [[nodiscard]] Price price(std::span<const Count> order);
    // Register-ticks held by the order priced last.
    [[nodiscard]] stx_priroda::dispatch::Holding holding() const noexcept { return ledger_.cost(); }
    [[nodiscard]] std::span<const Count> route() const & noexcept { return route_; }
    std::span<const Count> route() const && =delete;
private:
    struct Node {
        Count head{absent};
        Count dependencies{};
        Count waiting{};
        Count cluster{absent};
        bool drains{};
    };
    struct Edge {
        Count target{};
        Count next{};
        bool completion{};
    };
    std::vector<ReadyRow> rows_{};
    std::vector<Node> nodes_{};
    std::vector<Edge> edges_{};
    std::vector<Count> ready_{};
    std::vector<Count> route_{};
    // described_ is never issued from, so each order starts from the same
    // values. ledger_ is the working copy of the order being priced.
    Residency described_{};
    Residency ledger_{};
    Dates barrier_{};
    Architecture target_{};
    bool drains_{};
    bool bounded_{true};
    bool started_{};

    void follow(stx_priroda::dispatch::Ready& clock) const noexcept;
    void arrive(stx_priroda::dispatch::Ready& clock,Site site) const noexcept;
    void issue(stx_priroda::dispatch::Ready& clock,Site site) noexcept;
    void restart();
    [[nodiscard]] Price propose(Count& choices);
    [[nodiscard]] stx_priroda::dispatch::Priority offer(
        const stx_priroda::dispatch::Ready& clock,Site site,Count previous) const noexcept;
};
} // namespace stx_gate
