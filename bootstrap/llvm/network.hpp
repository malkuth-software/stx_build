#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace stx_boot {
using Index=std::uint32_t;
using Cost=std::uint64_t;
constexpr Index absent=0xffffffffU;
constexpr Index vertex_limit=8000000U;
constexpr Index edge_limit=32000000U;

struct Unit { Index id{}; };
struct Link { Unit from{}; Unit to{}; };

// Structural work counts a represented site once per direct call site.
// Chain follows the heaviest sequence of descendants. Neither predicts
// an iteration count, an indirect target, or which branch will execute.
struct Weight {
    Cost work{};
    Cost chain{};
    Index depth{1U};
    Index incoming{};
    Index flags{};
};
constexpr Index recursive=1U;
constexpr Index opaque=2U;
constexpr Index saturated=4U;
constexpr Index multiple=8U;
void add(Cost& total,Cost item,Index& flags) noexcept;
void inherit(Weight& parent,const Weight& child) noexcept;

// How often a block runs for each entry to its function, in 1/65536ths of
// a visit. This is an estimate. It may rank work and weight a report, but
// no move is ever allowed because of it.
struct Visits { Cost parts{}; };
constexpr Cost one_visit=65536U;
constexpr Cost visit_limit=Cost{1}<<47U;
[[nodiscard]] Visits visits(Cost frequency,Cost entry) noexcept;
// cost times visits, rounded down, in integers alone so that every host
// gets the same answer.
[[nodiscard]] Cost scale(Cost cost,Visits visits) noexcept;

struct Summary {
    Index components{};
    Index cycles{};
    Index internal_edges{};
    Index depth{};
    Index saturated_nodes{};
    Index resolved{};
};

// Iterative SCC condensation. IDs are local to this network. An edge
// points from a caller to a callee or from a block to a successor.
// Components are numbered in forward topological order. Clients can
// revise a body price in reverse order before its callers are consumed.
class Network final {
public:
    void build(Index count,std::span<const Link> edges);
    [[nodiscard]] Summary propagate(std::span<Weight> costs);
    [[nodiscard]] std::span<const Unit> children(Unit node) const & noexcept;
    std::span<const Unit> children(Unit node) const && =delete;
    [[nodiscard]] std::span<const Unit> members(Index component) const & noexcept;
    std::span<const Unit> members(Index component) const && =delete;
    [[nodiscard]] Index component(Unit node) const noexcept { return component_[node.id]; }
    [[nodiscard]] Index size() const noexcept { return summary_.components; }
private:
    std::vector<Index> first_{};
    std::vector<Unit> next_{};
    std::vector<Index> component_{};
    std::vector<Index> group_{};
    std::vector<Unit> ordered_{};
    Summary summary_{};
};
} // namespace stx_boot
