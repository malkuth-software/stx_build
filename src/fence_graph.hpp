#pragma once

#include <stx_priroda/residency.hpp>
#include <cstdint>
#include <span>
#include <vector>

// One window graph under one accounting rule. The graph knows nothing about
// LLVM. The clock here restates the encoder's ordered-issue rule for explicit
// edges, so an order can be priced after an edge or a drain has been removed.
// Under today's fences the caller checks it against the encoder itself.
namespace stx_fences {
using Index=std::uint32_t;
using stx_priroda::Tick;
using stx_priroda::Bank;
using stx_priroda::Pressure;
using stx_priroda::dispatch::Lane;

inline constexpr Index none=0xffffffffU;

struct Node {
    Lane lane{};
    Bank result{Bank::none};
    // Service time, and the longest service time when one is known.
    Tick charge{1U};
    Tick longest{1U};
    // The part of a call's service during which the callee itself issues.
    Tick busy{};
    // The callee's own time. It is counted in the callee's blocks.
    Tick child{};
    Tick longest_child{};
    // The block of a trace this node came from.
    Index home{};
    // Uses an issue slot. A marker does not.
    bool issues{true};
    // Keeps its incoming position. Nothing crosses it.
    bool fixed{};
    // Waits for all earlier work, then restarts the clock.
    bool drain{};
    // Later starts wait for its completion.
    bool gate{};
    // Released bookkeeping. No cost, no order, no operands.
    bool absent{};
};

// Every edge requires the producer to be placed first. A waiting edge also
// holds the consumer's start until the producer has finished.
struct Edge {
    Index from{};
    Index to{};
    bool wait{};
};

// Value identities: inputs first, then one per node.
struct Graph {
    std::vector<Node> nodes{};
    std::vector<Edge> edges{};
    std::vector<Bank> inputs{};
    std::vector<Index> reads{};
    std::vector<Index> reads_end{};
    std::vector<unsigned char> exported{};
    // Executions that leave after each home block. One entry for a block.
    std::vector<Tick> leave{};
    // Every upper cost is known and some node's differs from its lower cost.
    // When none differs the two clocks agree, and one unknown hides them all.
    bool bounded{};

    // Sorts the edges and builds both adjacency lists. Call once, last.
    void seal();
    [[nodiscard]] std::span<const Edge> into(Index node) const &;
    [[nodiscard]] std::span<const Edge> out_of(Index node) const &;
    [[nodiscard]] std::span<const Index> operands(Index node) const &;
    std::span<const Edge> into(Index) const && = delete;
    std::span<const Edge> out_of(Index) const && = delete;
    std::span<const Index> operands(Index) const && = delete;
private:
    std::vector<Edge> outward_{};
    std::vector<Index> in_start_{};
    std::vector<Index> out_start_{};
};

struct Cost {
    // Executions times ticks, callee time excluded.
    Tick weighted{};
    Tick longest{};
    Pressure peak{};
    // Ticks to each exit, callee time included.
    std::vector<Tick> exits{};
};

struct Rule {
    stx_priroda::Architecture architecture{};
    // Ignore the register budget.
    bool unlimited{};
    // No exit of a trace may become later than before.
    bool every_exit{};
    // The published hierarchy's rule: the peak may never rise, even when it
    // stays inside the budget.
    bool frozen_peak{};
};

struct Plan {
    std::vector<Index> order{};
    Cost cost{};
};

[[nodiscard]] std::vector<Index> incoming(const Graph& graph);

// True when the order keeps every edge and every fixed node.
[[nodiscard]] bool legal(const Graph& graph,std::span<const Index> order);

// Replays an order. Throws if the order breaks an edge or moves a fixed node.
[[nodiscard]] Cost price(const Graph& graph,std::span<const Index> order,const Rule& rule);

// No order can cost less than this under the graph's rule.
[[nodiscard]] Tick floor(const Graph& graph,const Rule& rule);

// Rule 1 and rule 2: costs may not rise, the budget or the incoming peak may
// not be exceeded, and time must fall. Equal means unchanged.
[[nodiscard]] bool improves(const Graph& graph,const Cost& offer,const Cost& current,
                            const Cost& original,const Rule& rule);

// Orders every window with Priroda's ready queue. Each proposal is replayed
// and kept only when it improves. Legal starting orders are tried first.
[[nodiscard]] Plan improve(const Graph& graph,const Rule& rule,
                           std::span<const std::vector<Index>> starts);
} // namespace stx_fences
