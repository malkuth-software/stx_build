#pragma once
#include "image.hpp"
#include <cstdio>
#include <string_view>

namespace stx_priroda {
[[nodiscard]] Architecture architecture(std::string_view name);
[[nodiscard]] const char* label(Kind kind) noexcept;
[[nodiscard]] Document load_flow(std::FILE& input, Architecture arch);
[[nodiscard]] Document read_flow(const std::string& path, Architecture arch);
[[nodiscard]] Document read_image(const std::string& path);
[[nodiscard]] std::size_t write_image(const Document& input, const std::string& path);
}
