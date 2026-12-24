#pragma once
#include <stx_priroda/bound.hpp>
#include <cstdint>
#include <vector>

// Large straight-line scenes around a schedule known to be best. One
// dependent chain, the spine, sets the finish. Independent strands fill
// its waits and end in it. The chain length is a lower bound on any order,
// and the planted order reaches it within the register budget.
namespace stalls_study {
using namespace stx_priroda;

struct Stream {
    std::uint64_t state{};
    [[nodiscard]] std::uint64_t draw() noexcept;
    [[nodiscard]] Count choose(Count n) noexcept;
    [[nodiscard]] bool chance(Count percent) noexcept;
};

struct Shape {
    Architecture architecture{};
    Count sites{};
    // Percent of free issue slots the planted schedule uses.
    Count density{};
    // Percent of loads without an upper cost.
    Count endless{};
    bool vectors{};
};

struct Scene {
    Tape planted{};
    // Marks loads whose delay has no bound, by planted position.
    std::vector<unsigned char> endless{};
    Tick floor{};
};

// How the scene is disordered. Drift swaps legal neighbours at random and
// never lets the live values pass the budget. Shuffle draws any legal order.
enum class Disorder : std::uint8_t { drift, shuffle };

[[nodiscard]] Scene plant(const Shape& shape,std::uint64_t seed);
[[nodiscard]] std::vector<Site> disorder(const Scene& scene,Architecture architecture,Disorder kind,
                                         Count sweeps,std::uint64_t seed);
} // namespace stalls_study
