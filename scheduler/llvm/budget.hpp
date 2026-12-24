#pragma once
#include <cstdint>
#include <memory>
#include <vector>

// The price solver of Priroda's third allocator (docs/registers.md, "The third
// version: one budget over two levels"). It knows nothing of LLVM: a pair of
// levels arrives as values with places and changes, points on the line with a
// budget each, and grandchildren as curves.
namespace stx_budget {
using Cost=std::int64_t;
// Larger than any finite sum the solver forms: a cost that forbids.
constexpr Cost infinite=Cost{1}<<44;

// A place of one value: a node (an instruction, a block's entry or exit) or
// the gap between two nodes, covering the line points [first, first+count);
// or a level the value passes through unused, with one state for all of it:
// a child covering all its points, or a grandchild with none. Such a place
// also lists the grandchildren it passes, grand_count entries of the
// value's grand from grand_first: their dual prices it, their units count it.
struct Place {
    std::uint32_t first{};
    std::uint32_t count{};
    std::uint32_t grand_first{};
    std::uint32_t grand_count{};
    // A use needs the register; a definition sets it and clears memory.
    bool use{};
    bool def{};
    // Fixed by the level around (down pass): -1 free, else 0 or 1.
    std::int8_t fixed_register{-1};
    std::int8_t fixed_invalid{-1};
    // Fixed out of a register by the repair.
    bool lowered{};
    // A recomputable value's definition that may be left out: then it is
    // deleted and the value recomputed where it is raised. Keeping it costs
    // its visits; the value's cost is counted from minus this (the report
    // counts recomputable instructions after allocation less before).
    Cost drop{};
};

// Between consecutive places: raising costs raise, a store costs store,
// weighted by visits. frozen: a critical edge that was not split, where
// nothing may change. into_def: the later place is a definition, where
// memory's validity starts again.
struct Change {
    std::uint32_t from{};
    std::uint32_t to{};
    Cost raise{};
    Cost store{};
    bool frozen{};
    bool into_def{};
};

struct Value {
    // Units of its bank's budget one register of its class takes.
    std::uint32_t width{1U};
    // LLVM can recompute it: no memory needed out of a register.
    bool remat{};
    std::vector<Place> places{};
    std::vector<Change> changes{};
    std::vector<std::uint32_t> grand{};
};

// A level two below the pair, as its curve: the least cost of its interior
// for h units kept through it, from index shift on (the units the level
// around already keeps through it). weight scales its dual's steps.
struct Grandchild {
    // The dual value for each h, a lower bound; and the repaired plan's
    // cost, which decisions use (empty: the lower curve).
    std::vector<Cost> curve{};
    std::vector<Cost> upper{};
    std::uint32_t shift{};
    Cost weight{256};
};

struct Problem {
    std::uint32_t points{};
    std::vector<Cost> budget{};
    // Visits of each point's block, for the size of λ's steps.
    std::vector<Cost> weight{};
    std::vector<Value> values{};
    std::vector<Grandchild> grandchildren{};
};

struct Settings {
    unsigned steps{16U};
    unsigned repair_every{4U};
};

// The outcome of one solve. lower is the best dual value, always a lower
// bound of the model's least cost; upper is the repaired plan's cost (with
// the grandchildren's curves at the units chosen), present when feasible.
struct Plan {
    bool feasible{};
    Cost lower{};
    Cost upper{};
    unsigned steps{};
    // Per value, per place: in a register, and memory invalid.
    std::vector<std::vector<std::uint8_t>> in_register{};
    std::vector<std::vector<std::uint8_t>> invalid{};
    std::vector<std::uint32_t> through_units{};
};

// Points where every value that could hold a register fits the budget keep
// λ at zero. lambda and mu are read as the starting prices and left at the
// last step's, for the next solve to start from.
[[nodiscard]] Plan solve(const Problem& problem,const Settings& settings,std::vector<Cost>& lambda,
                         std::vector<Cost>& mu);

// The cuts of one problem kept between its solves, which differ only in
// budgets and prices (the root's callee-saved counts, the retries after a
// binding failure): a cut whose value has the same shape keeps its flow.
class Warm final {
public:
    Warm();
    ~Warm();
    Warm(Warm&&) noexcept;
    Warm& operator=(Warm&&) noexcept;
    Warm(const Warm&)=delete;
    Warm& operator=(const Warm&)=delete;
    void clear();

private:
    struct State;
    std::unique_ptr<State> state_;
    friend Plan solve(const Problem& problem,const Settings& settings,std::vector<Cost>& lambda,std::vector<Cost>& mu,
                      Warm& warm);
};

[[nodiscard]] Plan solve(const Problem& problem,const Settings& settings,std::vector<Cost>& lambda,
                         std::vector<Cost>& mu,Warm& warm);

// The real cost of a labelling: raisings and stores, weighted, no prices.
[[nodiscard]] Cost real_cost(const Value& value,const std::vector<std::uint8_t>& in_register,
                             const std::vector<std::uint8_t>& invalid);

// Units that must hold a register at each point whatever the prices: uses
// still live after the point, definitions, places fixed in a register.
void forced_load(const Problem& problem,std::vector<Cost>& load);

// Tests only: one value's least cut under each price vector in turn (one
// price per place), on one graph warm-started from step to step.
[[nodiscard]] std::vector<Cost> least_cuts(const Value& value,const std::vector<std::vector<Cost>>& prices);

// Study only: the work the cuts did on this thread since the last reset.
struct Work {
    std::uint64_t cuts{};
    std::uint64_t flows{};
    std::uint64_t phases{};
    std::uint64_t scanned{};
    std::uint64_t nodes{};
    std::uint64_t biggest{};
    std::uint64_t kept{};
    std::uint64_t failed_rounds{};
    std::uint64_t failed_none{};
    std::uint64_t failed_taken{};
    std::uint64_t improved{};
};
[[nodiscard]] Work& work();
} // namespace stx_budget
