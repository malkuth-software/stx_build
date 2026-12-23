#include "boundary.hpp"

namespace stx_llvm {
Demand later_of(const Demand& a,const Demand& b) noexcept {
    Demand both{a.least>b.least?a.least:b.least,std::nullopt};
    if (a.most && b.most) both.most=*a.most>*b.most?*a.most:*b.most;
    return both;
}
Downstream downstream(const llvm::Function&,const llvm::MachineBasicBlock*) noexcept {
    return Downstream{};
}
void report(const Outcome&) noexcept {}
} // namespace stx_llvm
