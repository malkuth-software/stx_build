#pragma once

namespace llvm {
class Module;
class TargetMachine;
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

// The machine is the one code will be generated with.
void reshape(llvm::Module& module,const llvm::TargetMachine& machine);
} // namespace stx_boot
