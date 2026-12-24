#pragma once

#include <stx_priroda/dispatch.hpp>
#include <array>
#include <cstdint>
#include <vector>

namespace shuffle_study {
using namespace stx_priroda;
using dispatch::Order;
constexpr Count width=dispatch::capacity;
constexpr Count input_limit=6U;
constexpr Count none=0xffffffffU;
constexpr Count first_size=10U;
constexpr Count strata=20U;

enum class Population : std::uint8_t { certified, open };
struct Cost {
    Count finish{};
    Count peak{};
};

struct Check {
    Cost input{};
    Cost witness{};
    Count bound{};
};

struct Task {
    Kind kind{};
    Count duration{};
    Count a{};
    Count b{none};
};

struct Graph {
    std::array<Task,width> nodes{};
    Count count{};
    Count inputs{};
};

// Only scrambled is presented to Scene. The witness, graph identities and
// certificates stay on the grading side of the benchmark.
struct Case {
    Tape scrambled{};
    std::array<Check,2> evidence{};
    std::uint64_t geometry{};
    Count forks{};
};

struct SampleCounts {
    std::uint64_t proposals{};
    std::uint64_t discarded{};
    std::uint64_t duplicate{};
    std::uint64_t identity{};
    std::uint64_t digest{};
};

struct Stream {
    std::uint64_t state{};
    [[nodiscard]] std::uint64_t draw() noexcept;
    [[nodiscard]] Count choose(Count n) noexcept;
};

class Identities final {
public:
    explicit Identities(Count limit);
    [[nodiscard]] bool insert(std::uint64_t code);
private:
    std::vector<std::uint64_t> seen_{};
    Count room_{};
};

class Generator final {
public:
    Generator(Population group, Count cases, std::uint64_t seed, Identities& history);
    void next(Count number, Case& sample);
    [[nodiscard]] SampleCounts counts() const noexcept { return stats_; }
private:
    Population group_;
    Stream jobs_;
    Stream shuffle_;
    Identities& history_;
    SampleCounts stats_{};
    Count limit_{};
    Count produced_{};
};

[[nodiscard]] Cost replay(const Tape& input, const Order& permutation, Architecture arch);
[[nodiscard]] Order natural(Count n);
void materialize(const Tape& input, const Order& permutation, Tape& output);
void independent_check(const Tape& input, const Order& result, Architecture arch);
[[nodiscard]] Count lower(const Graph& graph, Architecture arch);
[[nodiscard]] std::uint64_t identity(const Graph& graph);
void to_tape(const Graph& graph, Tape& destination);
} // namespace shuffle_study
