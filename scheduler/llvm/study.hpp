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
    // "evictions": a value that finds no register costs a save and a
    // reload in the price. Off by default: the count, taken from IR or
    // machine liveness before allocation, does not track the spills and
    // reloads really in the finished code (bootstrap/study/price.py), and
    // charging it did not reduce them. The reports still count it.
    bool evictions{};
    // "keep-incoming": a machine region whose plan does not win keeps the
    // order it came in with, as before 2026-12-23. By default LLVM's own
    // strategy orders it, register pressure included, as with the stage
    // off: rule 1's "unchanged" is what LLVM would have done. The name
    // "llvm-unless-won" is still accepted and asks for that default.
    bool keep_incoming{};
    // "moves-free": a winning plan is not refused for the moves it costs
    // the register allocator, as before 2026-12-23.
    bool moves_free{};
    // "astra": the machine stage asks the engine's planner and picker, as
    // before 2026-12-23, in place of the backwards placement and slide.
    bool astra{};
    // "slide-even": the slide spends its budget of attempts evenly along
    // the line in place of where the pressure is highest.
    bool slide_even{};
    // "no-bunch": the slide without the eager buncher, as on 2026-12-23
    // before it: clusters are linked, nothing is bound into cars.
    bool no_bunch{};
};
[[nodiscard]] const Study& study();

// The budget orders are priced with: one sequential line of work, unless
// the study asks for the published one.
[[nodiscard]] stx_priroda::Architecture pricing(stx_priroda::Architecture machine);
} // namespace stx_gate
