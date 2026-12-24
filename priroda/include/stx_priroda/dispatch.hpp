#pragma once

#include "encoder.hpp"
#include <array>

namespace stx_priroda::dispatch {

// Each site is identified by its position in the incoming topological tape.
// A dispatch chooses a permutation only. The caller's tape is never edited.
inline constexpr Count capacity = 29U;
inline constexpr Count input_capacity = 16U;
inline constexpr Count maximum_delay = 1U << 20U;

enum class Failure : std::uint8_t {
    unprepared, extent, duration, operand, unsupported, machine, storage, dependency
};

// longest is the original time-only priority. conserve prioritizes reuse
// when it can avoid opening another slot. slack limits that deferral by
// the downstream lengths while the minimum entry peak is still attainable.
enum class Policy : std::uint8_t { longest, conserve, slack };

struct Entry {
    // One release date per parameter. Later readiness still reserves storage
    // from entry. Carried values are additional, unrelated live-throughs.
    std::array<Count,input_capacity> ready{};
    Pressure carried{};
};

// Additional precedence edges consume no value storage. Each bit names
// an earlier site. Demand is the delay beyond an operation's result,
// used only for priority. A scope can include draining calls and groups.
struct Interface {
    std::array<std::uint32_t,capacity> predecessors{};
    std::array<Count,capacity> demand{};
};

struct Order {
    std::array<Site,capacity> sites{};
    Count length{};
    Tick finish{};
    Pressure peak{};
};

using Result = std::variant<Order,Failure>;
using Validation = std::variant<std::monostate,Failure>;

// prepare owns a compact copy of the facts needed for dispatch. On failure
// the scene becomes unprepared. No input borrow survives the operation.
// An immutable scene can be read concurrently with different entry dates.
class Scene final {
public:
    [[nodiscard]] Validation prepare(const Tape& input) noexcept;
    [[nodiscard]] Validation prepare_scope(const Tape& input,const Interface& boundary) noexcept;
    [[nodiscard]] Result schedule(Architecture architecture, Policy policy,
                                  const Entry& entry = {}) const noexcept;
private:
    using Mask = std::uint32_t;
    using Values = std::uint64_t;
    struct Work {
        Values reads{};
        Mask parents{};
        Mask children{};
        Count charge{};
        Count rank{};
    };
    struct Storage {
        Mask new_integers{};
        Mask new_vectors{};
        Mask free_integers{};
        Mask free_vectors{};
        Count integers{};
        Count vectors{};
    };
    static constexpr Count max_values = capacity + input_capacity;
    std::array<Work,capacity> work_{};
    std::array<Mask,max_values> uses_{};
    Values vector_values_{};
    Mask loads_stores_{};
    Mask heavy_{};
    Mask drains_{};
    Mask initial_{};
    Storage storage_{};
    Count parameters_{};
    Count length_{};
    Count horizon_{};
    template<bool scope>
    [[nodiscard]] Validation index(const Tape& input,const Interface* boundary) noexcept;
    template<Policy rule,bool vectors,bool drains>
    [[nodiscard]] Result issue(Budget limits, const Entry& entry) const noexcept;
    template<Policy rule>
    [[nodiscard]] Result select(Budget limits,const Entry& entry) const noexcept;
};

[[nodiscard]] const char* reason(Failure failure) noexcept;
} // namespace stx_priroda::dispatch
