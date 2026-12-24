// MIR.Core module 1, `base`: the symbols the compiler itself references.
//
// Kept in an object of their own so that an image which also links a C++
// runtime (the sanitized test images link libc++abi for the sanitizer
// runtimes) takes these from exactly one archive member: whichever member
// the linker selects first defines all three, and the other is never pulled.

#include "mir/core/base.hpp"

// MIR declares no virtual function, but a compiler places these in a vtable
// for a pure or deleted virtual, and no C++ runtime is linked (amendment
// core-1): define them as traps so that an image never needs libc++abi or a
// C runtime for them. `_purecall` is the Microsoft name, the others the
// Itanium names; each is defined on every system, which costs nothing where
// it is not referenced.
extern "C" [[noreturn]] void __cxa_pure_virtual() {
    ::mir::core::trap(::mir::core::Fault::unreachable, MIR_SITE);
}

extern "C" [[noreturn]] void __cxa_deleted_virtual() {
    ::mir::core::trap(::mir::core::Fault::unreachable, MIR_SITE);
}

extern "C" [[noreturn]] int _purecall() {
    ::mir::core::trap(::mir::core::Fault::unreachable, MIR_SITE);
}
