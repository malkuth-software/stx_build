// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#ifndef PORTMAN_RECORD_HPP
#define PORTMAN_RECORD_HPP

namespace portman_fixture {

template <unsigned Alignment>
struct alignas(Alignment) alignas(8) Record final {
    unsigned weight;
    unsigned sample;
};

template <unsigned Alignment>
[[nodiscard]] constexpr unsigned score(const Record<Alignment>& item) noexcept {
    const unsigned result = item.weight * item.sample;
    return result;
}

using Row = Record<32>;
static_assert(alignof(Row) == 32);
static_assert(sizeof(Row) == 32);
static_assert(score(Row{2U, 21U}) == 42U);

} // namespace portman_fixture

#endif
