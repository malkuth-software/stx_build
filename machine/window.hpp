#pragma once

#include <stx_priroda/dispatch.hpp>
#include <array>
#include <cstdint>
#include <span>
#include <variant>
#include <vector>

// A rank over original LLVM scheduling units. No instruction constructors,
// operand rewriting, new registers or addresses cross this boundary.
namespace stx_machine {
using stx_priroda::Architecture;
using stx_priroda::Count;
using stx_priroda::Site;
using Mask=std::uint32_t;
constexpr Count extent=stx_priroda::dispatch::capacity;
constexpr Count path_limit=64;
constexpr Count charge_limit=stx_priroda::dispatch::maximum_delay/(extent+1U);

struct Bytes { std::uint64_t value{}; };
struct Access { Bytes width{}; Bytes alignment{}; };
struct Lines { Count minimum{}; Count maximum{}; };
struct Times { Count low{}; Count usual{}; Count high{}; };
struct Transfers {
    Bytes line{};
    Times fetch{4,8,300};
    Times write{1,2,300};
};
struct Clock { Count finish{}; Count predicate{}; };
enum class Failure : std::uint8_t {
    shape, unknown_width, unknown_line, overflow, unsupported, edge, refusal, paths, regression, unchanged
};
enum class Unit : std::uint8_t { simple, product, divide, read, write };
enum class Goal : std::uint8_t { ordinary, spread, predicate };
using Range=std::variant<Failure,Times>;
using Coverage=std::variant<Failure,Lines>;
[[nodiscard]] Coverage footprint(Access access,Bytes line) noexcept;
[[nodiscard]] Range duration(Unit kind,Access access,const Transfers& transport) noexcept;

// 'prior' is the full order mask. 'wait' is the subset that contributes
// completion-to-start delays. 'release' and 'demand' are known boundary
// dates and remaining lengths supplied by the larger analysis.
struct Operation {
    Mask prior{};
    Mask wait{};
    Unit kind{};
    Times time{};
    Count release{};
    Count demand{};
};
struct Graph {
    Architecture architecture{};
    Mask predicate{};
    std::array<Operation,extent> nodes{};
    Count size{};
};
struct Sequence {
    std::array<Site,extent> sites{};
    Count size{};
};
struct Delta { std::int32_t finish{}; std::int32_t predicate{}; };
struct Difference {
    Delta worst{};
    Mask worst_finish{};
    Mask worst_predicate{};
    Count supports{};
    Clock baseline{};
    Clock proposal{};
};
using Comparison=std::variant<Failure,Difference>;
using Proposal=std::variant<Failure,Sequence>;
using Price=std::variant<Failure,Clock>;

[[nodiscard]] Mask flag(Count index) noexcept;
[[nodiscard]] Sequence original(Count count) noexcept;
[[nodiscard]] bool legal(const Graph& graph,const Sequence& order) noexcept;
[[nodiscard]] Price nominal(const Graph& graph,const Sequence& order) noexcept;
[[nodiscard]] Price extreme(const Graph& graph,const Sequence& order,Mask slow) noexcept;
[[nodiscard]] Comparison compare(const Graph& graph,const Sequence& before,const Sequence& after) noexcept;

// Issue priority is advisory. A Plan can only be built from a valid
// topological order with a proved model bound for this exact region.
class Plan final {
public:
    [[nodiscard]] static std::variant<Failure,Plan> screen(const Graph& graph,
        const Sequence& baseline,const Sequence& candidate) noexcept;
    [[nodiscard]] Count rank(Site original) const noexcept;
    [[nodiscard]] Count size() const noexcept { return count_; }
    [[nodiscard]] Difference difference() const noexcept { return difference_; }
private:
    explicit Plan(const Sequence& order,Difference difference) noexcept;
    std::array<Count,extent> ranks_{};
    Count count_{};
    Difference difference_{};
};
using Decision=std::variant<Failure,Plan>;

// One workspace per invoking thread. Reserve before processing regions.
// Proposals never retain borrows of the input and own only site indices.
class Workspace final {
public:
    Workspace();
    [[nodiscard]] Proposal suggest(const Graph& graph,Goal goal);
    [[nodiscard]] Decision advise(const Graph& graph);
private:
    stx_priroda::Tape tape_{};
    stx_priroda::dispatch::Scene dispatch_{};
};

// A graph identifies an advisory price, never an executable order.
// Collisions evict one entry. Every field used to establish a decision
// must compare equal before that decision is reusable.
struct Reuse {
    std::uint64_t queries{};
    std::uint64_t hits{};
    std::uint64_t evictions{};
};
class RankTable final {
public:
    RankTable();
    [[nodiscard]] Decision advise(const Graph& graph,Workspace& workspace);
    [[nodiscard]] Reuse counts() const noexcept { return counts_; }
private:
    struct Entry {
        Graph graph{};
        Decision decision{Failure::shape};
    };
    static constexpr Count capacity=128U;
    std::vector<Entry> slots_;
    Reuse counts_{};
};
} // namespace stx_machine
