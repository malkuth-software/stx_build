#include "boundary.hpp"

namespace stx_llvm {
Hints hints(const llvm::Function&,const llvm::MachineBasicBlock*) noexcept { return Hints{}; }
void report(const Outcome&) noexcept {}
} // namespace stx_llvm
