#pragma once

namespace llvm {
class SchedBoundary;
class MachineFunction;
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

[[nodiscard]] bool suppliesPressure(const llvm::MachineFunction& function) noexcept;
[[nodiscard]] bool owns(const llvm::ScheduleDAGMILive& dag) noexcept;
// Takes the next instruction of the region's route from LLVM's top queue.
// Only an instruction LLVM has released, with no hazard left, is taken.
[[nodiscard]] llvm::SUnit* pick(llvm::ScheduleDAGMILive& dag,llvm::SchedBoundary& top);
void generic(const llvm::ScheduleDAGMILive& dag);
} // namespace stx_llvm
