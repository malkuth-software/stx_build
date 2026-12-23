#pragma once
#include "blocks.hpp"
#include <vector>

namespace stx_priroda::stalls {

// Work limits. A window is priced once and then ordered at most this many
// times. Each choice weighs at most attention sites from nine shelves. The
// cost is linear in sites and edges, apart from one sort and a logarithm
// in the queue and in the storage ledger.
inline constexpr Count maximum_levels=4U;
inline constexpr Count maximum_passes=1U+3U*(2U+maximum_levels);
inline constexpr Count attention=4U;

// Site orders single instructions. Repeated gives the instruction level
// the same number of further passes over its own result that block gets,
// which separates the value of blocks from the value of trying again.
enum class Grain : std::uint8_t { site, repeated, block };

struct Audit {
    Count windows{};
    Count sites{};
    Count refused{};
    Count passes{};
    // Windows whose chosen order came from each source.
    Count by_site{};
    Count by_block{};
    Count blocks{};
    Count levels{};
    // Orders that passed the cap although their base sequence did not. The
    // storage ledger promises there are none.
    Count overruns{};
    // Windows over budget where an order that fits was found but is slower.
    Count fits_slower{};
};

struct Quote {
    Claim claim;
    // Finish at every upper cost, with probe for each unknown one. The new
    // order may not raise it. It is never counted as an improvement.
    Tick stretch{};
};

struct Proposal {
    // New position to original site. Empty means unchanged.
    std::vector<Site> order{};
    Quote before;
    Quote after;
    Audit audit{};
};

// Orders every window of a tape. Services is empty, or one Bound per site
// whose lower cost is the site's charge. The model behind baseline must be
// the encoding of the same tape. Nothing is committed here.
[[nodiscard]] std::vector<Site> plan(const Tape& tape,const Encoder& baseline,Architecture architecture,
                                     std::span<const Bound> services,Grain grain,Audit& audit);

// Plans, replays the whole tape on both clocks and keeps the new order
// only if it improves the price of the incoming one.
[[nodiscard]] Proposal propose(const Tape& tape,Architecture architecture,Grain grain=Grain::block,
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
[[nodiscard]] Quote price(const Tape& tape,Architecture architecture,std::span<const Bound> services={});

} // namespace stx_priroda::stalls
