#pragma once
#include "order.hpp"
#include <array>
#include <optional>
#include <span>
#include <vector>

namespace stx_priroda::stalls {
// A block summary costs (inputs+1) machine sweeps over its own sites.
// These limits make that a constant per site.
inline constexpr Count block_sites=64U;
inline constexpr Count block_inputs=16U;

struct Range { Count first{}; Count end{}; };

// A read either holds a register until it happens or only waits for an
// earlier effect. Both kinds carry a completion date.
struct Read { Count value{}; bool holds{}; };
struct Reader { Count site{}; bool holds{}; };

// A graph indexed both ways for ordering. Values below size() are results
// of the site with the same number. Later ones come from outside.
class Window final {
public:
    // Replaces the previous window and keeps its storage. Checks the graph.
    // Readers stay unindexed until index() is called.
    void describe(const Graph& graph);
    void index();
    [[nodiscard]] Count size() const noexcept { return static_cast<Count>(services_.size()); }
    [[nodiscard]] Count values() const noexcept { return static_cast<Count>(banks_.size()); }
    [[nodiscard]] Count edges() const noexcept { return static_cast<Count>(reads_.size()); }
    [[nodiscard]] Architecture architecture() const noexcept { return architecture_; }
    [[nodiscard]] const dispatch::Service& service(const Count site) const { return services_[site]; }
    [[nodiscard]] Flow flow(const Count site) const { return flows_[site]; }
    [[nodiscard]] Bank bank(const Count value) const { return banks_[value]; }
    // Live after the window, for a reader or an export further on.
    [[nodiscard]] bool kept(const Count value) const { return kept_[value]!=0U; }
    [[nodiscard]] Count holders(const Count value) const { return holders_[value]; }
    [[nodiscard]] bool open() const noexcept { return open_; }
    // No gate and no drain inside.
    [[nodiscard]] bool plain() const noexcept { return plain_; }
    // Neither clock differs if no service has padding.
    [[nodiscard]] bool certain() const noexcept { return certain_; }
    [[nodiscard]] bool bounded() const noexcept { return bounded_; }
    [[nodiscard]] bool endless(const Count site) const { return endless_[site]!=0U; }
    // The longest service with a known upper cost.
    [[nodiscard]] Tick longest() const noexcept { return longest_; }
    [[nodiscard]] Dates arrival(const Count value) const { return arrivals_[value-size()]; }
    [[nodiscard]] Pressure through() const noexcept { return through_; }
    [[nodiscard]] std::span<const LiveOut> exits() const & noexcept { return exits_; }
    std::span<const LiveOut> exits() const && = delete;
    [[nodiscard]] Count exit_count() const noexcept { return exit_count_; }
    [[nodiscard]] std::span<const Read> reads(const Count site) const & noexcept {
        const std::span<const Read> all(reads_);
        return all.subspan(reads_at_[site],reads_at_[site+1U]-reads_at_[site]);
    }
    std::span<const Read> reads(Count) const && = delete;
    [[nodiscard]] std::span<const Reader> readers(const Count value) const & noexcept {
        const std::span<const Reader> all(readers_);
        return all.subspan(readers_at_[value],readers_at_[value+1U]-readers_at_[value]);
    }
    std::span<const Reader> readers(Count) const && = delete;
private:
    void connect(const Graph& graph);
    std::vector<dispatch::Service> services_{};
    std::vector<Flow> flows_{};
    std::vector<Bank> banks_{};
    std::vector<unsigned char> kept_{};
    std::vector<unsigned char> endless_{};
    std::vector<Count> holders_{};
    std::vector<Dates> arrivals_{};
    std::vector<LiveOut> exits_{};
    // One entry more than there are sites or values.
    std::vector<Count> reads_at_{};
    std::vector<Read> reads_{};
    std::vector<Count> readers_at_{};
    std::vector<Reader> readers_{};
    std::vector<Count> cursor_{};
    std::vector<Count> seen_{};
    Pressure through_{};
    Tick longest_{};
    Count exit_count_{};
    Architecture architecture_{};
    bool open_{};
    bool plain_{true};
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
    // Every site alone. The instruction level is this partition. It has no
    // summaries: a site's inputs are its reads. Each call replaces the
    // previous partition and keeps its storage. The window must be indexed
    // and must outlive the partition.
    void single(const Window& window,std::span<const Count> sequence);
    // End a block where the next site reads nothing from it, where the
    // next launch follows after more than patience empty ticks on either
    // clock, where the next site reads an endless delay in the block, or
    // where the summary limits are met.
    void cut(const Window& window,std::span<const Count> sequence,
             std::span<const Dates> launches,Tick patience);

    [[nodiscard]] bool singles() const noexcept { return singles_; }
    [[nodiscard]] Count size() const noexcept {
        return static_cast<Count>(singles_?sequence_.size():blocks_.size());
    }
    [[nodiscard]] Range sites(const Count block) const {
        if (singles_) return Range{block,block+1U};
        return blocks_[block].sites;
    }
    // Only for a partition that was cut.
    [[nodiscard]] const Block& operator[](const Count block) const & { return blocks_[block]; }
    const Block& operator[](Count) const && = delete;
    [[nodiscard]] std::span<const Count> sequence() const & noexcept { return sequence_; }
    std::span<const Count> sequence() const && = delete;
    [[nodiscard]] Count owner(const Count site) const { return owner_[site]; }
    [[nodiscard]] std::span<const Read> inputs(const Count block) const & noexcept {
        if (singles_) return (*window_).reads(sequence_[block]);
        const std::span<const Read> all(ports_);
        const Range range=blocks_[block].inputs;
        return all.subspan(range.first,range.end-range.first);
    }
    std::span<const Read> inputs(Count) const && = delete;
    [[nodiscard]] std::span<const Read> outputs(const Count block) const & noexcept {
        const std::span<const Read> all(ports_);
        if (singles_) return all.subspan(block,1U);
        const Range range=blocks_[block].outputs;
        return all.subspan(range.first,range.end-range.first);
    }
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
    // A block's sites with their sources resolved to block positions or
    // input numbers, so every sweep runs over the same short list.
    struct Source { Count index{}; bool outside{}; };
    struct Step {
        Count sources_end{};
        dispatch::Lane lane{};
        Delay cost{};
    };
    void sweep(Budget limits,Count row,Delay& final,Delay& complete);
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
    std::vector<Step> steps_{};
    std::vector<Source> sources_{};
    std::array<Delay,block_sites> launches_{};
    std::vector<Count> port_{};
    std::vector<Count> stamp_{};
    std::vector<Count> uses_{};
    const Window* window_{};
    bool singles_{};
};

} // namespace stx_priroda::stalls
