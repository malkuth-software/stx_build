#pragma once
#include "encoder.hpp"
#include <span>

namespace stx_priroda::dispatch {

// LLVM owns the graph, candidate set and target checks. The client stores
// one row per incoming instruction. The two dates follow the same choices.
enum class Lane : std::uint8_t { ordinary, memory, product };
struct Service {
    Lane lane{};
    Count minimum{1U};
    Count padding{};
    Count demand{};
};

struct Dates {
    Tick minimum{};
    Tick padded{};
};

struct ReadyRow {
    Service service{};
    Dates available{};
    Dates tail{};
};

struct Candidate {
    Site site{};
    bool raises_excess{};
    bool continues_group{};
};

struct Priority {
    Tick launch{};
    Tick protected_launch{};
    Tick remaining{};
    Site site{};
    bool raises_excess{};
    bool continues_group{};

    [[nodiscard]] bool before(const Priority& other) const noexcept;
};

// The client initializes service and incoming dates, then walks the
// value and memory edges once in reverse dependency order. No graph
// or instruction is copied. All storage must outlive the cursor.
class Ready final {
public:
    Ready(Architecture architecture,std::span<ReadyRow> rows);
    void follow(Site producer,Site consumer) noexcept;
    [[nodiscard]] Priority price(Candidate candidate) const noexcept;
    [[nodiscard]] Dates issue(Site site) noexcept;
    void release(Site consumer,Dates completion) noexcept;
    [[nodiscard]] Dates launched() const noexcept { return Dates{minimum_.now,padded_.now}; }
    [[nodiscard]] Dates finish() const noexcept { return finish_; }
    [[nodiscard]] Tick floor() const noexcept { return horizon_; }
private:
    struct Cursor {
        Tick now{};
        Count issued{};
        Count memory{};
        Count products{};
    };

    [[nodiscard]] Tick start(const Cursor& cursor,Lane lane,Tick ready) const noexcept;
    static void advance(Cursor& cursor,Lane lane,Tick at) noexcept;
    const Budget budget_;
    std::span<ReadyRow> rows_;
    Cursor minimum_{};
    Cursor padded_{};
    Dates finish_{};
    Tick horizon_{};
};
} // namespace stx_priroda::dispatch
