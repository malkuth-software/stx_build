#pragma once
#include <stx_priroda/blocks.hpp>

namespace stx_priroda::stalls::detail {

// Storage safety for an order built out of sequence. The base sequence is
// a schedule already known to fit. Blocks may start early and overlap. At
// any moment the blocks already open can finish inside the storage they
// reserved, and the rest can then run in base order. The ledger keeps what
// that fallback would need at every remaining block, so a block may open
// only if the fallback still fits. No choice can lead into a corner.
class Reserve final {
public:
    void reset(const Window& window,const Blocks& blocks);
    // Whether the base sequence itself stays within the cap.
    [[nodiscard]] bool fits(Pressure cap) const noexcept;
    // The most the base sequence holds. Read it before anything opens.
    [[nodiscard]] Pressure crest() const noexcept;
    // Opening the block now would keep both banks within the cap while it
    // and every open block finish. One comparison per bank.
    [[nodiscard]] bool room(Count block,Pressure cap) const noexcept;
    // Given room, the fallback path would stay within the cap as well.
    [[nodiscard]] bool safe(Count block,Pressure cap) const noexcept;
    // The block leaves more storage in use than it found.
    [[nodiscard]] bool grows(Count block) const noexcept;
    void open(Count block);
    // The site at this base position has run. The last one closes its block.
    void advance(Count block,Count position) noexcept;
    // The first block in base order that has not opened.
    [[nodiscard]] Count front() const noexcept { return front_; }
private:
    struct Level { std::int32_t integer{}; std::int32_t vector{}; };
    // The blocks that still have to read a value. Parity is the exclusive
    // or of their numbers, so a single remaining one can be named.
    struct Readers { Count count{}; Count parity{}; };
    struct Value {
        Count first{};
        Count latest{};
        Readers unopened{};
        Readers unclosed{};
        Bank bank{};
        bool kept{};
        // More than one block reads it, its producer's own included, so no
        // block knows in advance that it reads last.
        bool shared{};
        bool inner{};
    };
    [[nodiscard]] static Level unit(Bank bank,std::int32_t amount) noexcept;
    [[nodiscard]] static Level higher(Level a,Level b) noexcept;
    static void add(Level& sum,Level amount) noexcept;
    void settle(std::size_t node) noexcept;
    void raise(Count end,Level amount) noexcept;
    [[nodiscard]] Level most(Count end) const noexcept;
    void profile(const Window& window,const Blocks& blocks);
    void finish(Value& value,Count block) noexcept;
    const Window* window_{};
    const Blocks* blocks_{};
    std::vector<Value> values_{};
    std::vector<Count> readers_{};
    // Net change once every open block has finished, and once only closed
    // blocks have. They differ while a shared value is still being read.
    std::vector<Level> change_{};
    std::vector<Level> settled_{};
    // By base position: the most the block still needs from here on, above
    // the count at its entry. The entry after its last site is its result.
    std::vector<Level> ahead_{};
    std::vector<unsigned char> opened_{};
    std::vector<Count> left_{};
    std::vector<Level> after_{};
    std::vector<Level> top_{};
    std::vector<Level> shift_{};
    std::size_t leaves_{};
    // Live values, with every open block at the most it still needs.
    Level bound_{};
    Count front_{};
    Count running_{};
};

} // namespace stx_priroda::stalls::detail
