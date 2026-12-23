#pragma once

#include "bound.hpp"
#include "dispatch.hpp"
#include "program.hpp"

namespace stx_priroda::hierarchy {

// Each pair is one store before a child and one load on return. The two
// banks have independent fixed capacities. A local overrun, unknown bank
// or opaque invocation prevents a complete frame plan.
struct Frames {
    Pressure local_peak{};
    Tick integer_pairs{};
    Tick vector_pairs{};
};

enum class Storage : std::uint8_t { resident, save_across_calls };

// Which levels order a body. Strands adds the stall level after islands.
enum class Depth : std::uint8_t { islands, strands };

// One invocation. Elapsed includes all bound callees. Peak includes the
// caller values carried through a callee and that callee's nested peak.
// Elapsed excludes frame transfers, which stay a separate objective.
struct Price {
    Tick elapsed{};
    Pressure peak{};
    Frames frames{};
};

struct Level {
    Count proposed{};
    Count blocked{};
    Count reordered{};
    Count committed{};
};

struct Record {
    Price original{};
    Price minimum{};
    Price inherited{};
    Price micro{};
    Price regions{};
    Price strands{};
    Price selected{};
    // What a caller needs of this body. An opaque call anywhere below
    // leaves the upper cost unknown and the lower cost as selected.
    Bound cost{Bound::exact(0U)};
    Tick child_before{};
    Tick child_after{};
    Tick waits_before{};
    Tick waits_after{};
    Count opaque{};
    Count depth{};
    Count call_moves{};
    Count guided{};
    // Computed from the whole subtree, independently of the caller's label.
    bool read_only{};
    Count tightened_calls{};
    Level leaves{};
    Level groups{};
    Level stalls{};
    Level calls{};
    // New position to original site ID. Empty means unchanged.
    std::vector<Site> order{};
};

struct Solution {
    explicit Solution(Architecture architecture) : program(architecture) {}
    Program program;
    std::vector<Record> records{};
};

struct Hint {
    Function function{};
    Site call{};
    Count delay{};
};

// A bottom-up traversal over already bound function versions. Children
// precede parents. Costs are inherited on every call. Input remains
// unchanged on failure. Optional estimates affect priorities only.
[[nodiscard]] Solution solve(const Program& source,std::span<const Hint> hints={},
                             Storage storage=Storage::resident,Depth depth=Depth::islands);

struct Expansion {
    Tick finish{};
    Tick waits{};
    Tick invocations{};
    Tick operations{};
    Pressure peak{};
};

// Independent bounded diagnostic replay. A real call is an exclusive
// interval. The explicit stack avoids recursion on untrusted input.
[[nodiscard]] Expansion expand(const Program& source,Function root,Tick operation_limit);
} // namespace stx_priroda::hierarchy
