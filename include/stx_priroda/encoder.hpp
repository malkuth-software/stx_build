#pragma once

#include <cstdint>
#include <span>
#include <variant>
#include <vector>

namespace stx_priroda {
using Tick = std::uint64_t;
using Count = std::uint32_t;
constexpr Count maximum_sites = 4000000U;
constexpr Count maximum_operands = 16000000U;
constexpr Tick maximum_charge = 1000000000000ULL;

// The first two are the published budgets: two or four starts in a tick and
// the few registers one window may count on. The line budgets price work
// instead. Every instruction takes its own tick, how much runs at once is
// left to the processor, and the registers are all that a function can
// allocate on every chip of the platform. They fit a caller that counts
// the values passing through a window as well as those it mentions.
enum class Architecture : std::uint8_t { arm64, x86_64, arm64_line, x86_64_line };
enum class Bank : std::uint8_t { none, integer, vector, unknown };
enum class Kind : std::uint8_t {
    compute, multiply, divide, load, store, decision, branch, marker,
    call, fixed_call, opaque, cut, ordered_call, external_call
};
struct Budget {
    Count integer_values{};
    Count vector_values{};
    Count issue{};
    Count memory{};
};
[[nodiscard]] Budget budget(Architecture architecture);

struct Site { Count index{}; };
struct Gap { Count index{}; };
struct Value { Count id{}; };
inline constexpr Value constant{0xffffffffU};

struct Operation {
    Kind kind{};
    Bank bank{};
    Count inputs_end{};
    Tick charge{};
};

// Arguments have the first value IDs. Operation i defines parameters.size()+i.
// inputs_end is exclusive in the shared operand array. Input occurrences
// can repeat. Exported identities remain live through the last gap.
struct Tape {
    std::vector<Bank> parameters{};
    std::vector<Operation> code{};
    std::vector<Value> operands{};
    std::vector<Value> exports{};

    [[nodiscard]] Value append(Kind kind, Bank result, Tick charge, std::span<const Value> inputs);
};

struct Pressure {
    Count integer{};
    Count vector{};
    Count unresolved{};
};

struct Work {
    Tick transform{};
    Tick transport{};
    Tick decision{};
    Tick call{};
    Tick opaque{};
    Count unknown_calls{};
    Count calls{};
    Count loads{};
    Count stores{};
};

enum class Wait : std::uint8_t { none, issue, memory_port, heavy_unit, operand, memory_order, control, drain };

struct Moment {
    Tick start{};
    Tick finish{};
    Tick completion{};
    Tick tail{};
    Tick after_result{};
    Tick bypass{};
    Tick wait{};
    std::int64_t balance{};
    Count operand_source{constant.id};
    Wait cause{};
};

struct Summary {
    Work work{};
    Tick finish{};
    Tick exposed_wait{};
    Tick exposed_transport{};
    Tick exposed_operands{};
    Tick exposed_control{};
    Tick exposed_capacity{};
    Tick exposed_drain{};
    Tick terminal_wait{};
    Pressure peak{};
    Count anchors{};
    Count sites{};
    Tick site_visits{};
    Tick encoded_bytes{};
};

enum class Refusal : std::uint8_t {
    range, fixed_boundary, predecessor, consumer, effect_boundary,
    backward_edge, invalid_charge, incompatible
};
struct Price {
    Tick finish{};
    std::int64_t delta{};
};
// For a positive service time, an increase first spends hidden_extra.
// A reduction can save at most recoverable before a different path wins.
struct Sensitivity {
    Tick hidden_extra{};
    Tick recoverable{};
};
using Response = std::variant<Sensitivity,Refusal>;
struct Limits { Gap first{}; Gap last{}; };
using Quote = std::variant<Price,Refusal>;
using Inventory = std::variant<Pressure,Refusal>;
using Interval = std::variant<Limits,Refusal>;

[[nodiscard]] const char* reason(Refusal refusal) noexcept;
[[nodiscard]] const char* cause(Wait wait) noexcept;

// The tape is borrowed only while constructing this immutable index. All
// queries are independent and allocation-free. Positions refer to the
// unedited baseline. A gap immediately before or after a call is a no-op.
class Encoder final {
public:
    Encoder(const Tape& tape, Architecture architecture);
    [[nodiscard]] Summary summary() const noexcept;
    [[nodiscard]] Moment at(Site site) const;
    [[nodiscard]] Pressure live(Gap gap) const;
    [[nodiscard]] Interval limits(Site anchor) const noexcept;
    [[nodiscard]] Quote move(Site anchor, Gap target) const noexcept;
    [[nodiscard]] Inventory move_pressure(Site anchor, Gap target) const noexcept;
    [[nodiscard]] Inventory carried(Site anchor, Gap target) const noexcept;
    [[nodiscard]] bool same_piece(Site a, Site b) const noexcept;
    [[nodiscard]] Quote split(Gap position, Tick charge) const noexcept;
    [[nodiscard]] Quote call_price(Site anchor, Tick duration) const noexcept;
    [[nodiscard]] Quote edge(Site producer, Site consumer, Tick extra) const noexcept;
    [[nodiscard]] Quote extend(Site site, Tick extra) const noexcept;
    [[nodiscard]] Quote retime(Site site, Tick duration) const noexcept;
    [[nodiscard]] Response sensitivity(Site site) const noexcept;
    [[nodiscard]] Quote replace_piece(Gap within, Tick replacement) const noexcept;
    [[nodiscard]] std::span<const Moment> ticker() const & noexcept;
    std::span<const Moment> ticker() const && = delete;
private:
    friend class Image;
    Encoder() = default;
    struct Cut {
        Tick prefix{};
        Tick suffix{};
        Tick left_join{};
        Tick right_join{};
        Count piece{};
    };
    struct Piece {
        Count begin{};
        Count end{};
        Tick cost{};
        Tick joined{};
        Count first{};
        Count last{};
        Count previous_wall{};
        Count next_wall{};
        Count first_change{};
        Count middle_change{};
        Count end_change{};
        Bank output{};
        bool movable{};
    };
    struct Change {
        Count gap{};
        Bank bank{};
    };
    Summary aggregate_{};
    std::vector<Cut> cuts_{};
    std::vector<Piece> pieces_{};
    std::vector<Moment> timeline_{};
    std::vector<Pressure> pressure_{};
    std::vector<Pressure> maxima_{};
    std::vector<Change> changes_{};
    void encode_lifetimes(const Tape& tape);
    void prepare_maxima();
    void account_storage() noexcept;
    void encode_times(const Tape& tape, Budget machine);
    void encode_bypasses(const Tape& tape, Budget machine);
    [[nodiscard]] Pressure maximum(Count first, Count end) const noexcept;
    [[nodiscard]] Quote price(Tick result) const noexcept;
};

} // namespace stx_priroda
