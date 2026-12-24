#pragma once

namespace llvm {
class FunctionPass;
class MachineRegisterInfo;
class Register;
class TargetMachine;
class TargetRegisterInfo;
} // namespace llvm

// Priroda's register assignment on Arm64 (docs/registers.md). The private
// compiler's overlay of TargetPassConfig.cpp asks assigns_registers when it
// builds the pipeline. If the answer is yes it adds create_assignment and
// then LLVM's greedy allocator with left_to_greedy as its filter, so greedy
// allocates only the functions Priroda left alone. Otherwise the pipeline is
// LLVM's own.
namespace stx_llvm {
// STX_REGISTERS=own (the first version, in line order) or loops (the
// second, bottom-up by loops) and an Arm64 target. The switch is read once.
[[nodiscard]] bool assigns_registers(const llvm::TargetMachine& machine);
[[nodiscard]] llvm::FunctionPass* create_assignment();
// Greedy's filter: true for a register greedy should allocate, which is
// every register of a function Priroda did not take or abandoned.
[[nodiscard]] bool left_to_greedy(const llvm::TargetRegisterInfo& info,const llvm::MachineRegisterInfo& registers,
                                  llvm::Register reg);
// Study only: with STX_REGISTERS_STATS set on Arm64, a pass after the rewrite
// names the callee-saved registers each function writes, whichever allocator
// ran. It changes nothing.
[[nodiscard]] bool reports_registers(const llvm::TargetMachine& machine);
[[nodiscard]] llvm::FunctionPass* create_register_report();
// Study only, with the report: before allocation, the recomputable
// instructions, so the report can count what an allocator recomputed.
[[nodiscard]] llvm::FunctionPass* create_register_recorder();
} // namespace stx_llvm
