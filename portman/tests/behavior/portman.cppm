// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
export module portman;

export template <unsigned Scale>
[[nodiscard]] constexpr unsigned scaled(const unsigned input) noexcept {
    const unsigned value = Scale * input;
    return value;
}
