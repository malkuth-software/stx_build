#pragma once
#include <stx_priroda/encoder.hpp>

namespace stx_gate {
// What a study may ask for beside the design's own rules. STX_STUDY names
// them, separated by commas. It is read once. Without it every build uses
// the same rules, so the result still depends on the program alone.
struct Study {
    // "two-starts": the published budget, which lets work beside other work
    // look free. Eviction, line and work prices are left out with it.
    bool two_starts{};
    // "raise": work may rise above a branch wherever LLVM calls it safe,
    // although the other ways out then do more.
    bool raise{};
    // "sink-raised": raised work is not protected from LLVM's own sinking
    // pass, so the two can be measured apart. Only means something beside
    // "raise".
    bool sink_raised{};
};
[[nodiscard]] const Study& study();

// The budget orders are priced with: one sequential line of work, unless
// the study asks for the published one.
[[nodiscard]] stx_priroda::Architecture pricing(stx_priroda::Architecture machine);
} // namespace stx_gate
