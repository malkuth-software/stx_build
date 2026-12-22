#pragma once
#include "encoder.hpp"
#include <array>
#include <memory>

namespace stx_priroda {

struct Function { Count index{}; };

// The client identifies a particular ABI, effects, path, alias partition
// and invocation assumptions. Different identities cannot substitute.
enum class Effects : std::uint8_t { ordered, independent };
struct Contract {
    Tick identity{};
    Bank result{Bank::none};
    Effects effects{Effects::ordered};
};

struct Binding {
    Site call{};
    Function callee{};
};

struct FunctionCost {
    Summary local{};
    Work expanded{};
    Tick invocations{};
};

// Register already encoded callees first. An unresolved edge, recursive
// call or path without a known trip count must stay opaque in its caller.
// Each binding adds the child's price to the site's own call overhead.
// A selected root caches invocation multiplicities. Queries compare to
// that root without revisiting callers, callees or other functions.
class Program final {
public:
    explicit Program(Architecture architecture);
    Program(const Program&) = delete;
    Program& operator=(const Program&) = delete;
    Program(Program&& other) noexcept;
    Program& operator=(Program&& other) noexcept;
    [[nodiscard]] Function add(Contract contract, Tape body, std::span<const Binding> bindings);
    void select(Function root);
    [[nodiscard]] FunctionCost cost(Function target) const;
    [[nodiscard]] Tick visits(Function target) const;
    [[nodiscard]] Quote move(Function target, Site anchor, Gap destination) const noexcept;
    [[nodiscard]] Quote substitute(Function target, Function candidate) const noexcept;
    [[nodiscard]] Quote substitute(Function target, const Program& revisions, Function candidate) const noexcept;
    [[nodiscard]] Quote extend(Function target, Site site, Tick extra) const noexcept;
    [[nodiscard]] Quote retime(Function target, Site site, Tick duration) const noexcept;
    [[nodiscard]] Quote edge(Function target, Site from, Site to, Tick extra) const noexcept;
    [[nodiscard]] Quote split(Function target, Gap gap, Tick duration) const noexcept;
    [[nodiscard]] Quote replace_piece(Function target, Gap gap, Tick duration) const noexcept;
    [[nodiscard]] const Encoder& body(Function target) const &;
    const Encoder& body(Function) const && = delete;
    [[nodiscard]] const Tape& trace(Function target) const &;
    const Tape& trace(Function) const && = delete;
    [[nodiscard]] std::span<const Binding> bindings(Function target) const &;
    std::span<const Binding> bindings(Function) const && = delete;
    [[nodiscard]] Contract contract(Function target) const;
    [[nodiscard]] Architecture architecture() const noexcept { return architecture_; }
    [[nodiscard]] Count size() const noexcept;
    [[nodiscard]] Count shapes() const noexcept { return shapes_; }
    [[nodiscard]] Function representative(Function target) const;
private:
    friend class Image;
    struct Body {
        Contract contract{};
        std::unique_ptr<Tape> original{};
        Function representative{};
        std::vector<Binding> references{};
        std::unique_ptr<Encoder> code{};
        FunctionCost cost{};
    };
    std::vector<Body> bodies_{};
    std::vector<Tick> multiplicity_{};
    Architecture architecture_{};
    Function root_{};
    Count sites_{};
    Count operands_{};
    Count parameters_{};
    Count shapes_{};
    // A direct-address dictionary. Zero means unoccupied. A collision
    // costs one comparison or a fresh encoding. It never proves equality.
    std::array<Count,4096> dictionary_{};
    [[nodiscard]] Quote scale(Function target, Quote local) const noexcept;
};
} // namespace stx_priroda
