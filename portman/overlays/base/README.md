# Portman base overlays

SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

These changes to LLVM 23.1.7 derive from the [STX.Build repeated-read experiments](https://github.com/malkuth-software/stx_build/tree/19a3bd6a2dc1fb3c2f63b537a4d136350bda57e8/bootstrap/patches). Each applies independently to the release. Apply selected entries in numeric order and rebuild their consumers together.

| Overlay | Scope |
|---|---|
| 01 | Save the size across the byte copy when a nonvolatile scalar other than an enum fits. Keep the original address evaluation and reloads for classes, unions, enums and volatile types. Preserve the alias-safe growth path. |
| 02 | Fetch the existing attribute vector once. Arm aliases take precedence, then ordinary aliases, then builtin attributes. The overloadable exclusion applies to the third case only. |
| 03 | Reuse a checked extent for nonvolatile scalars other than enums on fills and same-element pointer ranges that fit. Preserve calls to overloaded address operators, including free operators found for enums. Keep growth and user iterators on their original paths. |
| 04 | Use the result of placement construction for scalar arguments and a scalar destination. User constructors and conversions retain the original code. |
| 05 | Take both buffers after reserve on the arithmetic swap path. Class types can specialize swap even if their representation is trivially copyable. Keep the original paths for them and for heap ownership exchange. |
| 06 | Mark the token-kind predicate with the same declaration attribute used by neighboring token functions. Keep its existing definition and link symbol. |
| 07 | Capture argument and exception discriminants before writing structural profiles. Preserve ordering and every individual profile word. |

The compiler can call user code merely by taking the address of a value. A free unary `operator&` on an enum can return a different element, and a trivially copyable class can perform an observable operation in its address overload. In both cases the original evaluation must survive. Run `portman/tests/vector_address.cpp` with each variant of the LLVM header, including unmodified 23.1.7. Exit 1 identifies a scalar control failure, 2 the class push and 3 the enum fill. The witnesses select existing immutable objects and never mutate the vector from a callback.

Run the upstream ADT tests including the SmallVector reference-invalidation tests. Compile `portman/tests/base.cpp` against each build's LLVM and Clang include trees and matching static libraries. Also build its object with unmodified headers and link that object to the changed libraries to exercise the out-of-line token symbol. Use matching assertions and ABI settings. The process exits zero on success. Retain the complete Clang build comparison as the acceptance test.

## Optional placement data

`portman/layout/clang-c3-262144.order` reproduces the [STX.Build function order](https://github.com/malkuth-software/stx_build/blob/1d64db23d1dc361d370b088883c48f7087a4127c/bootstrap/layout/orders/clang-c3-262144.order) byte for byte. Its SHA-256 is `f2179e757fe097d86161d5d3dffd552f353740f612699e988c2a9cc43aa866e7`. Supply it only as a separate construction variable for the compiler executable. All benchmark inputs keep their usual link flags.
