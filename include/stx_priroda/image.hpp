#pragma once
#include "program.hpp"
#include <string>

namespace stx_priroda {

struct Document {
    Program program;
    std::vector<std::string> labels{};
    explicit Document(Architecture arch) : program(arch) {}
};

// A versioned, address-free query image. Packing replaces caller storage
// only after success. Loading validates all offsets and capacities. No LLVM
// IR or scheduling pass is needed when loading an already encoded image.
class Image final {
public:
    static constexpr std::size_t byte_limit = 512U*1024U*1024U;
    static void pack(const Document& source, std::vector<std::uint8_t>& output);
    [[nodiscard]] static Document open(std::span<const std::uint8_t> bytes);
};

} // namespace stx_priroda
