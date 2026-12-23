// Private LLVM-header control. The payload types have internal linkage,
// keeping each instantiation local to this executable. No other LLVM
// translation unit can instantiate these exact vector specializations.
#include <llvm/ADT/SmallVector.h>
#include <array>
#include <cstdint>
#include <cstdio>

namespace {
using Word=std::uint32_t;
using Size=std::size_t;
constexpr Size count=4096;

template<Size words> struct Payload {
    std::array<Word,words> values{};
};

template<Size words> [[nodiscard]] Payload<words> fill(const Word n) {
    Payload<words> item{};
    Word k=n;
    for (Word& slot : item.values) {
        k=k*1664525U+1013904223U;
        slot=k;
    }
    return item;
}

struct Counts {
    Size appends{};
    Size interior{};
    Size boundaries{};
};

template<Size words,unsigned inline_count>
[[nodiscard]] bool exercise(Counts& result) {
    using Item=Payload<words>;
    llvm::SmallVector<Item,inline_count> values{};
    std::array<Item,count> expected{};
    for (Size i=0U;i<count;++i) {
        const bool full=i==values.capacity();
        const bool inside=i!=0U && (full || i%5U==0U);
        if (inside) {
            const Size slot=i/2U;
            expected[i]=expected[slot];
            // The source can be invalidated by allocation. Take a fresh
            // reference in the call and read nothing from it afterwards.
            values.push_back(values[slot]);
            ++result.interior;
            result.boundaries+=static_cast<Size>(full);
        } else {
            const Item fresh=fill<words>(static_cast<Word>(i));
            expected[i]=fresh;
            values.push_back(fresh);
        }
        ++result.appends;
        if (values.size()!=i+1U || values.back().values!=expected[i].values) return false;
    }
    for (Size i=0U;i<count;++i) {
        if (values[i].values!=expected[i].values) return false;
    }
    return true;
}
} // namespace

int main() {
    Counts result{};
    if (!exercise<1U,0U>(result) || !exercise<1U,8U>(result)) return 1;
    if (!exercise<8U,0U>(result) || !exercise<8U,4U>(result)) return 2;
    if (!exercise<17U,0U>(result) || !exercise<17U,3U>(result)) return 3;
    if (!result.boundaries) return 4;
    std::printf("{\"appends\":%zu,\"from_element\":%zu,\"from_element_at_growth\":%zu}\n",
        result.appends,result.interior,result.boundaries);
    return 0;
}
