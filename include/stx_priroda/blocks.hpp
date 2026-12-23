#pragma once
#include "bound.hpp"
#include "ready.hpp"
#include <optional>
#include <span>
#include <vector>

namespace stx_priroda::stalls {
using dispatch::Dates;

// A block summary costs (inputs+1) machine sweeps over its own sites.
// These limits make that a constant per site.
inline constexpr Count block_sites=64U;
inline constexpr Count block_inputs=16U;

// The dates of one window stay below this on both clocks.
inline constexpr Tick horizon=Tick{1U}<<31U;

// Stands on the long clock for a delay nobody can bound. Each register can
// cover one known service while such a delay lasts, so this is about the
// longest delay an order could still hide. A longer one adds its excess
// to every order alike.
[[nodiscard]] Tick probe(const Tape& tape,Architecture architecture,std::span<const Bound> services);

struct Range { Count first{}; Count end{}; };

// A read either holds a register until it happens or only waits for an
// earlier effect. Both kinds carry a completion date.
struct Read { Count value{}; bool holds{}; };
struct Reader { Count site{}; bool holds{}; };

// Facts about a whole tape, computed once, that each window needs. Names
// is scratch for one window at a time and is restored before it returns.
struct Frame {
    Frame(const Tape& tape,Architecture architecture,std::span<const Bound> services);
    Tick unknown{};
    std::vector<Count> last{};
    std::vector<Count> demand{};
    std::vector<Count> names{};
};

[[nodiscard]] bool fence(Kind kind) noexcept;

// The work between two fences, renumbered from zero. Values below size()
// are results of the site with the same number. Later ones come from
// outside. Ordered effects appear as reads that hold no register.
class Window final {
public:
    // Services is empty, or one Bound per tape site whose lower cost is
    // that site's charge. Throws std::length_error if the known work does
    // not fit the clock.
    // Slow is the encoding at every upper cost, or baseline itself.
    Window(const Tape& tape,const Encoder& baseline,const Encoder& slow,Architecture architecture,
           Frame& frame,Range range,std::span<const Bound> services);
    [[nodiscard]] Count size() const noexcept { return static_cast<Count>(services_.size()); }
    [[nodiscard]] Count values() const noexcept { return static_cast<Count>(banks_.size()); }
    [[nodiscard]] Count edges() const noexcept { return static_cast<Count>(reads_.size()); }
    [[nodiscard]] Architecture architecture() const noexcept { return architecture_; }
    [[nodiscard]] const dispatch::Service& service(const Count site) const { return services_[site]; }
    [[nodiscard]] Bank bank(const Count value) const { return banks_[value]; }
    // Live after the window, for a reader or an export further on.
    [[nodiscard]] bool kept(const Count value) const { return kept_[value]!=0U; }
    [[nodiscard]] Count holders(const Count value) const { return holders_[value]; }
    // A drain or the end of the tape follows, so only the finish matters.
    // Otherwise the paths beyond a branch may each want a different value.
    [[nodiscard]] bool drained() const noexcept { return drained_; }
    // Neither clock differs if no service has padding.
    [[nodiscard]] bool certain() const noexcept { return certain_; }
    [[nodiscard]] bool bounded() const noexcept { return bounded_; }
    [[nodiscard]] bool endless(const Count site) const { return endless_[site]!=0U; }
    [[nodiscard]] Dates arrival(const Count value) const { return arrivals_[value-size()]; }
    [[nodiscard]] Pressure through() const noexcept { return through_; }
    [[nodiscard]] std::span<const Read> reads(Count site) const & noexcept;
    std::span<const Read> reads(Count) const && = delete;
    [[nodiscard]] std::span<const Reader> readers(Count value) const & noexcept;
    std::span<const Reader> readers(Count) const && = delete;
private:
    void connect(const Tape& tape,Range range,std::vector<Count>& names);
    void index_readers();
    std::vector<dispatch::Service> services_{};
    std::vector<Bank> banks_{};
    std::vector<unsigned char> kept_{};
    std::vector<unsigned char> endless_{};
    std::vector<Count> holders_{};
    std::vector<Dates> arrivals_{};
    std::vector<Count> outside_{};
    std::vector<Count> reads_end_{};
    std::vector<Read> reads_{};
    std::vector<Count> readers_end_{};
    std::vector<Reader> readers_{};
    Pressure through_{};
    Architecture architecture_{};
    bool drained_{};
    bool certain_{true};
    bool bounded_{true};
};

struct Change { std::int32_t integer{}; std::int32_t vector{}; };

// One strand of work as its parent sees it. Its sites keep their order and
// each reads something the strand already made. A short wait inside is
// offered to other blocks. A longer one ends the block, and so does any
// wait on a delay without a bound. Positions refer to the base sequence.
struct Block {
    Range sites{};
    Range inputs{};
    Range outputs{};
    Range effects{};
    std::size_t delays{};
    // From first launch to last completion with every input ready.
    Bound time{Bound::exact(0U)};
    // Registers above the count at entry. Only inputs that nothing else
    // reads are credited, so any placement needs at most this much.
    Pressure swell{};
    Change change{};
};

// A max-plus entry. Unreached stands for no path at all.
struct Delay {
    std::int64_t minimum{};
    std::int64_t padded{};
};
inline constexpr std::int64_t unreached=-(std::int64_t{1}<<60U);

// Contiguous blocks of one topological sequence. Contiguity makes the
// graph between blocks acyclic without a search.
class Blocks final {
public:
    // Every site alone. The instruction level is this partition.
    [[nodiscard]] static Blocks singles(const Window& window,std::span<const Count> sequence);
    // End a block where the next site reads nothing from it, where the
    // next launch follows after more than patience empty ticks on either
    // clock, where the next site reads an endless delay in the block, or
    // where the summary limits are met.
    [[nodiscard]] static Blocks cut(const Window& window,std::span<const Count> sequence,
                                    std::span<const Dates> launches,Tick patience);

    [[nodiscard]] Count size() const noexcept { return static_cast<Count>(blocks_.size()); }
    [[nodiscard]] const Block& operator[](const Count block) const & { return blocks_[block]; }
    const Block& operator[](Count) const && = delete;
    [[nodiscard]] std::span<const Count> sequence() const & noexcept { return sequence_; }
    std::span<const Count> sequence() const && = delete;
    [[nodiscard]] Count owner(const Count site) const { return owner_[site]; }
    [[nodiscard]] std::span<const Read> inputs(Count block) const & noexcept;
    std::span<const Read> inputs(Count) const && = delete;
    [[nodiscard]] std::span<const Read> outputs(Count block) const & noexcept;
    std::span<const Read> outputs(Count) const && = delete;
    // Loads and stores in the order they must keep.
    [[nodiscard]] std::span<const Count> effects(Count block) const & noexcept;
    std::span<const Count> effects(Count) const && = delete;

    // The summary matrix. A row is the block's first launch or one input's
    // arrival. A column is its last launch, its last completion, or one
    // output's completion. The block's dates are the largest sum of a row
    // date and an entry, exactly as for the machine run in isolation.
    static constexpr Count launch=0U;
    static constexpr Count last=0U;
    static constexpr Count finish=1U;
    [[nodiscard]] static constexpr Count input(const Count k) noexcept { return k+1U; }
    [[nodiscard]] static constexpr Count output(const Count k) noexcept { return k+2U; }
    [[nodiscard]] Delay delay(Count block,Count row,Count column) const noexcept;
private:
    Blocks()=default;
    void divide(const Window& window,std::span<const Dates> launches,Tick patience);
    void summarize(const Window& window);
    std::vector<Count> sequence_{};
    std::vector<Count> owner_{};
    std::vector<Block> blocks_{};
    std::vector<Read> ports_{};
    std::vector<Count> effects_{};
    std::vector<Delay> delays_{};
    // One entry per site, used for a block of that site alone.
    std::vector<Delay> services_{};
};

} // namespace stx_priroda::stalls
