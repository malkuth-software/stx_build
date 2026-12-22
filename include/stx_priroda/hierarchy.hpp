#pragma once

#include "dispatch.hpp"
#include "program.hpp"

namespace stx_priroda::hierarchy {

// One invocation. Elapsed includes all bound callees. Peak includes the
// caller values carried through a callee and that callee's nested peak.
struct Price {
    Tick elapsed{};
    Pressure peak{};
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
    Price selected{};
    Tick child_before{};
    Tick child_after{};
    Tick waits_before{};
    Tick waits_after{};
    Count opaque{};
    Count depth{};
    Count call_moves{};
    Count guided{};
    Level leaves{};
    Level groups{};
    Level calls{};
    // New position to original site ID. Empty means unchanged.
    std::vector<Site> order{};
};

struct Solution {
    explicit Solution(Architecture architecture) : program(architecture) {}
    Program program;
    std::vector<Record> records{};
};

// A bottom-up traversal over already bound function versions. Children
// precede parents. Costs are inherited on every call, never just once
// per distinct function. Input remains unchanged on failure.
struct Hint {
    Function function{};
    Site call{};
    Count delay{};
};

// Optional profile estimates for unbound external calls are consumed
// only by dispatch. They cannot change a charge, certificate or binding.
[[nodiscard]] Solution solve(const Program& source,std::span<const Hint> hints={});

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
