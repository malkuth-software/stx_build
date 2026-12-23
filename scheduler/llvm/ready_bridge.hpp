#pragma once

namespace llvm {
class SchedBoundary;
class MachineFunction;
class MachineInstr;
class ScheduleDAGMILive;
class SUnit;
class raw_ostream;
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

// A study raised this very instruction, so LLVM's sinking pass must not take
// it back down. Everything else in its block sinks as LLVM likes. The mark
// is PC-section metadata, the one kind LLVM carries from any IR operation to
// its instruction. release removes it once that pass is done, so nothing of
// it reaches the output.
constexpr char raised_mark[]="stx.raised";
[[nodiscard]] bool raised(const llvm::MachineInstr& instruction) noexcept;
void release(llvm::MachineFunction& function);
[[nodiscard]] bool suppliesPressure(const llvm::MachineFunction& function) noexcept;
[[nodiscard]] bool owns(const llvm::ScheduleDAGMILive& dag) noexcept;
// Takes the next instruction of the region's route from LLVM's top queue.
// Only an instruction LLVM has released, with no hazard left, is taken.
[[nodiscard]] llvm::SUnit* pick(llvm::ScheduleDAGMILive& dag,llvm::SchedBoundary& top);
void generic(const llvm::ScheduleDAGMILive& dag);
// Study output: winning plans refused because they cost the allocator more
// moves than LLVM's order would, and the moves counted. Resets the counts.
void moves_line(llvm::raw_ostream& out);
} // namespace stx_llvm
