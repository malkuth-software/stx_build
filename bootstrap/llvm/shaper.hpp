#pragma once

namespace llvm {
class Module;
}
namespace stx_boot {
// The outer code generator owns the scope. There is no instrumentation
// or compiler dependency in the Clang sources being built.
class Scope final {
public:
    Scope();
    ~Scope();
    Scope(const Scope&)=delete;
    Scope& operator=(const Scope&)=delete;
private:
    bool active_{};
};

void reshape(llvm::Module& module);
} // namespace stx_boot
