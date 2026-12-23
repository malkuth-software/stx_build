#include "study.hpp"
#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <string_view>

namespace stx_gate {
namespace {
[[nodiscard]] Study parse() {
    Study result{};
    const char* raw=std::getenv("STX_STUDY");
    std::string_view rest(raw?raw:"");
    while (!rest.empty()) {
        const std::size_t end=std::min(rest.find(','),rest.size());
        const std::string_view name=rest.substr(0U,end);
        if (name=="two-starts") result.two_starts=true;
        else if (name=="raise") result.raise=true;
        else if (name=="sink-raised") result.sink_raised=true;
        else if (name=="evictions") result.evictions=true;
        else if (name=="keep-incoming") result.keep_incoming=true;
        else if (name=="moves-free") result.moves_free=true;
        else if (name=="astra") result.astra=true;
        else if (name=="slide-even") result.slide_even=true;
        else if (name=="no-bunch") result.no_bunch=true;
        else if (name=="llvm-unless-won") result.keep_incoming=false;
        else throw std::invalid_argument("unknown STX_STUDY name");
        rest.remove_prefix(std::min(end+1U,rest.size()));
    }
    return result;
}
} // namespace

const Study& study() {
    static const Study chosen=parse();
    return chosen;
}

stx_priroda::Architecture pricing(const stx_priroda::Architecture machine) {
    using stx_priroda::Architecture;
    if (study().two_starts) return machine;
    if (machine==Architecture::arm64) return Architecture::arm64_line;
    if (machine==Architecture::x86_64) return Architecture::x86_64_line;
    return machine;
}
} // namespace stx_gate
