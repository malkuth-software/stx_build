#pragma once
#include "bound.hpp"
#include "ready.hpp"
#include <memory>
#include <span>

namespace stx_priroda::stalls {
using dispatch::Dates;

// The dates of one window stay below this on both clocks.
inline constexpr Tick horizon=Tick{1U}<<31U;

// How a site holds up the clock. Nothing starts before a gate or a drain
// has finished. A drain itself starts when everything before it has. The
// caller's edges say what may cross either. These are only their prices.
enum class Flow : std::uint8_t { plain, gate, drain };

struct Row {
    dispatch::Lane lane{};
    Flow flow{};
    // The register bank of its result. A site in the memory lane without
    // one is a store.
    Bank bank{Bank::none};
    // No known upper cost. Padding is then ignored.
    bool endless{};
    Count minimum{1U};
    Count padding{};
};

// Reader waits for value. Values below the number of rows are results of
// the row with that number. Later ones are live-ins. An edge that holds
// keeps the register until the reader starts. Edges come in any order and
// may repeat. A result is read only by later rows.
struct Edge {
    Count value{};
    Site reader{};
    bool holds{};
};

struct LiveIn {
    Bank bank{};
    // Ticks after the first possible launch in this window.
    Dates arrival{};
};

// One value wanted at one exit. The exit's cost is its latest such value
// plus the work that still follows on that path. The last exit of a window
// that falls through, and each branch inside it, are exits: name the branch
// itself as a value that does not hold. A value holds if it stays in its
// register to the end of the window. One that only an inner branch wants
// is better given as an edge to that branch.
inline constexpr Count no_exit=0xffffffffU;
struct LiveOut {
    Count value{};
    Count exit{no_exit};
    Count demand{};
    bool holds{true};
};

// Two sites that belong next to each other, first and then second, such as
// two accesses that LLVM clusters to become one paired access. A site is
// the first of at most one link and the second of at most one. The order
// returned keeps every linked pair adjacent and in this order wherever the
// edges allow it, whether or not anything else moved. What a pair costs
// once adjacent is the caller's to price.
struct Link {
    Site first{};
    Site second{};
};

// One window as its caller describes it. Rows are in incoming order. All
// spans are read during the call only.
struct Graph {
    Architecture architecture{};
    std::span<const Row> rows{};
    std::span<const Edge> edges{};
    std::span<const LiveIn> live_in{};
    std::span<const LiveOut> live_out{};
    std::span<const Link> links{};
    // Values that live across the window and are not named above.
    Pressure through{};
    Count exits{};
    // Work that is not a drain follows. It sees the next free slots and the
    // last memory accesses, so those may not come later either.
    bool open{};
    // What an unknown delay is taken as on the long clock. Zero derives it
    // from the longest known service and the integer registers.
    Tick long_delay{};
    // Allow a later finish if the order fits the budget only then. Only the
    // published budgets read it. On the line budgets a value that does not
    // fit is charged as an eviction and the times decide.
    bool relief{true};
};

// Work limits. A window is priced once and then ordered at most this many
// times. Each choice weighs at most attention sites from nine shelves. The
// cost is linear in sites and edges, apart from one sort and a logarithm
// in the queue and in the storage ledger.
inline constexpr Count maximum_levels=4U;
inline constexpr Count maximum_passes=1U+3U*(4U+maximum_levels);
inline constexpr Count attention=4U;

// From here on Grain::automatic goes on by strands. It is the smallest size
// measured at which strands beat the same number of further passes by
// single sites on each machine alone, by a sign test at one in a hundred.
// See docs/stalls.md for the counts.
inline constexpr Count strand_sites=150U;

// Site orders single instructions. Block goes on by strands. Repeated
// gives the instruction level the same number of further passes over its
// own result, which separates the value of blocks from that of trying again.
enum class Grain : std::uint8_t { automatic, site, repeated, block };

struct Audit {
    Count windows{};
    Count sites{};
    Count refused{};
    Count passes{};
    // Windows that met their bound as they came.
    Count settled{};
    // Windows whose chosen order came from each source.
    Count by_site{};
    Count by_block{};
    Count blocks{};
    Count levels{};
    // Orders that passed the cap although their base sequence did not. The
    // storage ledger promises there are none.
    Count overruns{};
    // Windows over budget, and those of them that now fit.
    Count over{};
    Count relieved{};
    // Links given, those left apart in the order returned, and windows
    // whose order changed only to bring linked sites together.
    Count links{};
    Count apart{};
    Count joined_only{};
};

struct Decision {
    // New position to incoming row. Empty means unchanged. The storage is
    // the planner's and is valid until its next order call. Before and
    // after are the prices of the search, before linked sites were brought
    // together.
    std::span<const Site> order{};
    Claim before;
    Claim after;
};

// The workspace for ordering windows one after another. It keeps the
// storage of the largest window so far and allocates only to exceed it.
// Use one planner per thread. The result depends on the graph alone.
class Planner final {
public:
    Planner();
    ~Planner();
    Planner(Planner&& other) noexcept;
    Planner& operator=(Planner&& other) noexcept;
    Planner(const Planner&)=delete;
    Planner& operator=(const Planner&)=delete;

    // Throws std::invalid_argument on a malformed graph and
    // std::length_error if its known work does not fit the clock. The
    // planner stays usable. Strands need plain rows, so a window with a
    // gate or a drain inside is ordered by single sites at any grain.
    [[nodiscard]] Decision order(const Graph& graph,Grain grain=Grain::automatic) &;
    // Totals over every window so far.
    [[nodiscard]] const Audit& audit() const & noexcept;
    const Audit& audit() const && =delete;
private:
    struct State;
    std::unique_ptr<State> state_;
    // The order before links are brought together.
    [[nodiscard]] Decision search(const Graph& graph,Grain grain) &;
};

} // namespace stx_priroda::stalls
