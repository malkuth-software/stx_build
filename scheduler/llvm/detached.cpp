#include "boundary.hpp"
#include "ready_bridge.hpp"

namespace stx_llvm {
Hints hints(const llvm::Function&,const llvm::MachineBasicBlock*) noexcept { return Hints{}; }
bool settled(const llvm::MachineBasicBlock&) noexcept { return false; }
void report(const Outcome&) noexcept {}
} // namespace stx_llvm
