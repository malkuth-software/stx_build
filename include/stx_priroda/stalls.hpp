#pragma once
#include "order.hpp"
#include <optional>
#include <vector>

namespace stx_priroda::stalls {

[[nodiscard]] bool fence(Kind kind) noexcept;

// Stands on the long clock for a delay nobody can bound. Each register can
// cover one known service while such a delay lasts, so this is about the
// longest delay an order could still hide. A longer one adds its excess
// to every order alike.
[[nodiscard]] Tick probe(const Tape& tape,Architecture architecture,std::span<const Bound> services);

// Describes windows of a tape as graphs, one at a time, for a planner. It
// borrows the tape, its encoding and the services for its whole life.
class Extract final {
public:
    Extract(const Tape& tape,const Encoder& baseline,Architecture architecture,
            std::span<const Bound> services);
    // The sites from first up to end, with no fence among them. The spans
    // are valid until the next call.
    [[nodiscard]] Graph graph(Count first,Count end) &;
private:
    const Tape& tape_;
    const Encoder& baseline_;
    Architecture architecture_{};
    std::span<const Bound> services_{};
    Tick unknown_{};
    // The encoding at every upper cost, if that differs.
    std::optional<Encoder> slow_{};
    std::vector<Count> last_{};
    std::vector<Count> demand_{};
    std::vector<Count> names_{};
    std::vector<Row> rows_{};
    std::vector<Edge> edges_{};
    std::vector<LiveIn> live_in_{};
    std::vector<LiveOut> live_out_{};
    std::vector<Count> outside_{};
    std::vector<Count> since_{};
};

struct Proposal {
    // New position to original site. Empty means unchanged.
    std::vector<Site> order{};
    Claim before;
    Claim after;
    Audit audit{};
};

// Orders every window of a tape. Services is empty, or one Bound per site
// whose lower cost is the site's charge. The model behind baseline must be
// the encoding of the same tape. Nothing is committed here. Without relief
// no window may finish later, even to fit the budget.
[[nodiscard]] std::vector<Site> plan(const Tape& tape,const Encoder& baseline,Architecture architecture,
                                     std::span<const Bound> services,Grain grain,Planner& planner,
                                     bool relief=true);

// Plans, replays the whole tape on both clocks and keeps the new order
// only if it improves the price of the incoming one.
[[nodiscard]] Proposal propose(const Tape& tape,Architecture architecture,Grain grain=Grain::automatic,
                               std::span<const Bound> services={});

// Whether a branch or marker, or a value read beyond one, comes later than
// before. The paths that leave there are not all on the tape, and one may
// not pay for another. Drains are exempt, as everything has arrived.
[[nodiscard]] bool exits_later(const Tape& tape,const Encoder& before,const Encoder& after,
                               std::span<const Site> order);

// The same program with its sites renumbered. Throws on an order that is
// not a permutation or that separates a value from its producer.
[[nodiscard]] Tape rearranged(const Tape& tape,std::span<const Site> order);

// Prices one order of a tape as it stands.
[[nodiscard]] Claim price(const Tape& tape,Architecture architecture,std::span<const Bound> services={});

} // namespace stx_priroda::stalls
