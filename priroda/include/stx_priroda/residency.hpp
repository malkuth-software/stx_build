#pragma once
#include "ready.hpp"
#include <vector>

namespace stx_priroda::dispatch {

// A name can be reused by a machine instruction. Give each definition a
// distinct local identity. An exported value has a permanent outside use.
struct Version { Count index{}; };
struct Holding {
    Dates integer{};
    Dates vector{};
};

class Residency final {
public:
    // Operations are described once in incoming order, reads before
    // definitions. Reserve an upper bound on the number of operands.
    void reset(Architecture arch,Count sites,Count operands,Pressure through={});
    [[nodiscard]] Version incoming(Bank bank);
    [[nodiscard]] Version define(Site producer,Bank bank);
    void read(Site consumer,Version value);
    void retain(Version value);
    void start() noexcept;

    // Constant-time question. Only the chosen site changes the ledger.
    [[nodiscard]] bool opens_excess(Site site) const noexcept;
    void issue(Site site,Dates launch) noexcept;
    [[nodiscard]] Pressure live() const noexcept { return active_; }
    [[nodiscard]] Pressure peak() const noexcept { return peak_; }
    [[nodiscard]] Holding cost() const noexcept { return cost_; }
private:
    struct Readers {
        Bank bank{};
        Count producer{};
        Count count{};
        Count parity{};
        Count last{};
    };
    struct Change {
        std::int32_t integer{};
        std::int32_t vector{};
        std::int32_t unknown{};
        Count first{};
        Count end{};
    };
    void credit(const Readers& readers) noexcept;
    std::vector<Readers> values_{};
    std::vector<Version> inputs_{};
    std::vector<Change> changes_{};
    Budget budget_{};
    Pressure active_{};
    Pressure peak_{};
    Dates prior_{};
    Holding cost_{};
    Count outside_{};
    Count capacity_{};
};
} // namespace stx_priroda::dispatch
