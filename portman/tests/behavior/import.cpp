// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
import portman;
static_assert(scaled<7>(6U) == 42U);
extern "C" unsigned use_module(const unsigned input) {
    const unsigned result = scaled<7>(input);
    return result;
}
