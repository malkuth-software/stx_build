#pragma once

namespace llvm {
class SchedBoundary;
class MachineFunction;
class MachineBasicBlock;
class ScheduleDAGMILive;
class SUnit;
}

namespace stx_llvm {
class Region final {
public:
    explicit Region(llvm::ScheduleDAGMILive& dag);
    ~Region();
    Region(const Region&)=delete;
    Region& operator=(const Region&)=delete;
    void finish();
private:
    llvm::ScheduleDAGMILive& owner_;
    bool active_{};
};

// Work was raised into this block against a price, so LLVM's own sinking
// pass, which prices nothing, must leave the block as it is. Defined with
// the level above: detached.cpp, or the bootstrap's IR stage.
[[nodiscard]] bool settled(const llvm::MachineBasicBlock& block) noexcept;
[[nodiscard]] bool suppliesPressure(const llvm::MachineFunction& function) noexcept;
[[nodiscard]] bool owns(const llvm::ScheduleDAGMILive& dag) noexcept;
// Takes the next instruction of the region's route from LLVM's top queue.
// Only an instruction LLVM has released, with no hazard left, is taken.
[[nodiscard]] llvm::SUnit* pick(llvm::ScheduleDAGMILive& dag,llvm::SchedBoundary& top);
void generic(const llvm::ScheduleDAGMILive& dag);
} // namespace stx_llvm
