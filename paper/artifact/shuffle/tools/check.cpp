#include "scene.hpp"

#include <array>
#include <cstdint>
#include <cstdio>

namespace {

using Word = std::uint32_t;
using Wide = std::uint64_t;
using Inputs = std::array<Word, 5>;

// Evaluate the expression with explicit 32-bit reductions. A leaf in the
// object under test never shares the harness's arithmetic or call order.
[[nodiscard]] Word reduce(const Wide value) noexcept {
    const Word bits = static_cast<Word>(value);
    return bits;
}

[[nodiscard]] Word expected(const Inputs& data) noexcept {
    const Wide gain = data[0];
    const Wide high = data[1];
    const Wide sample = data[2];
    const Wide origin = data[3];
    const Wide low = data[4];
    const Wide span = reduce(high - low);
    const Wide moment = reduce(low * span);
    const Wide energy = reduce(span * moment);
    const Wide gap = reduce(origin - low);
    const Wide adjustment = reduce(moment * gap);
    const Wide next = reduce(sample + adjustment);
    const Wide error = reduce(sample - span);
    const Wide product = reduce(next * error);
    const Wide divisor = energy | Wide{1};
    const Wide quotient = product / divisor;
    const Wide tail = reduce(next - energy);
    const Wide mass = reduce(quotient * gain);
    const Word result = reduce(tail + mass);
    return result;
}

[[nodiscard]] Word mismatch(const Inputs& data) noexcept {
    const shuffleboard::Tap tap{data[0]};
    const Word observed = shuffleboard::shuffleboard_score(tap, data[1], data[2], data[3], data[4]);
    const Word answer = expected(data);
    const Word error = static_cast<Word>(observed != answer);
    return error;
}

[[nodiscard]] Word discrepancies() noexcept {
    constexpr std::array<Word, 7> extremes{
        0U, 1U, 2U, 65535U, 0x7fffffffU, 0x80000000U, 0xffffffffU
    };
    Word errors = 0U;
    for (const Word a : extremes) {
        for (const Word b : extremes) {
            for (const Word c : extremes) {
                for (const Word d : extremes) {
                    for (const Word e : extremes) {
                        const Inputs tuple{a, b, c, d, e};
                        errors += mismatch(tuple);
                    }
                }
            }
        }
        const shuffleboard::Tap tap{a};
        const Word observed = shuffleboard::shuffleboard_score(tap, a, a, a, a);
        const Inputs equal{a, a, a, a, a};
        const Word answer = expected(equal);
        errors += static_cast<Word>(observed != answer);
    }
    Inputs values{};
    Word seed = 923991U;
    for (Word i = 0U; i < 100000U; ++i) {
        for (Word& value : values) {
            seed = seed * 1664525U + 1013904223U;
            value = seed;
        }
        errors += mismatch(values);
    }
    return errors;
}
} // namespace

int main() {
    const Word errors = discrepancies();
    if (errors != 0U) return 1;
    std::puts("116814 inputs matched, including 7 all-alias cases");
    return 0;
}
