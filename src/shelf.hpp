#pragma once
#include <stx_priroda/encoder.hpp>
#include <bit>
#include <limits>
#include <vector>

namespace stx_priroda::stalls::detail {

// A set of ranks below a fixed limit, read in ascending order. Each level
// summarizes 64 words of the one below, so an insertion, a removal and a
// step to the next member touch at most four words for any legal window.
class Shelf final {
public:
    static constexpr Count none=std::numeric_limits<Count>::max();
    void reset(const Count limit) {
        words_.clear();
        Count depth=0U;
        Count size=limit;
        do {
            size=(size+63U)/64U;
            begin_[depth]=static_cast<Count>(words_.size());
            words_.resize(words_.size()+size,0U);
            ++depth;
        } while (size>1U);
        depth_=depth;
    }
    [[nodiscard]] bool empty() const noexcept { return words_.empty() || !words_.back(); }
    void insert(const Count rank) noexcept {
        Count at=rank;
        for (Count d=0U;d<depth_;++d) {
            words_[begin_[d]+at/64U]|=std::uint64_t{1}<<(at%64U);
            at/=64U;
        }
    }
    void erase(const Count rank) noexcept {
        Count at=rank;
        for (Count d=0U;d<depth_;++d) {
            std::uint64_t& word=words_[begin_[d]+at/64U];
            word&=~(std::uint64_t{1}<<(at%64U));
            if (word) return;
            at/=64U;
        }
    }
    // The least member at or above rank.
    [[nodiscard]] Count next(const Count rank) const noexcept {
        Count at=rank;
        Count d=0U;
        while (d<depth_) {
            const Count word=at/64U;
            if (begin_[d]+word>=end(d)) return none;
            const std::uint64_t rest=words_[begin_[d]+word]>>(at%64U);
            if (rest) {
                at+=static_cast<Count>(std::countr_zero(rest));
                break;
            }
            at=word+1U;
            ++d;
        }
        if (d==depth_) return none;
        while (d) {
            --d;
            at=at*64U+static_cast<Count>(std::countr_zero(words_[begin_[d]+at]));
        }
        return at;
    }
private:
    [[nodiscard]] Count end(const Count depth) const noexcept {
        if (depth+1U<depth_) return begin_[depth+1U];
        return static_cast<Count>(words_.size());
    }
    // 64^4 exceeds maximum_sites.
    static_assert(maximum_sites<=64U*64U*64U*64U);
    Count begin_[5]{};
    Count depth_{};
    std::vector<std::uint64_t> words_{};
};

} // namespace stx_priroda::stalls::detail
