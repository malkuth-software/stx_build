// Link one generated object at a time. All comparisons are defined
// unsigned arithmetic, including the wraparound and variable shifts.
#include "kernels.hpp"
#include <array>
#include <cstdio>

namespace kernels {
extern "C" Word right_path(const Word value) noexcept {
    const Word changed=value+7U;
    return changed;
}

extern "C" Word left_path(const Word value) noexcept {
    const Word changed=value-9U;
    return changed;
}

namespace {
struct Sequence {
    Wide state{UINT64_C(186797)};
    [[nodiscard]] Word word() noexcept {
        state=state*UINT64_C(6364136223846793005)+UINT64_C(1442695040888963407);
        const Word value=static_cast<Word>(state>>32U);
        return value;
    }
};

struct Counts {
    Word cases{};
    Word first{};
    Word second{};
    Word passed{};
};

[[nodiscard]] bool test(const Word x,const Word y,const Word p,const Word q,
                        const Word t,Counts& counts) {
    ++counts.cases;
    Word output=x;
    const Word stored=p*q+7U;
    const Word read_back=(stored^q)*stored;
    const Word before=(y^q)*stored;
    const Word self=maybe_alias(output,output,p,q);
    if (self!=read_back || output!=stored) return false;
    output=x;
    const Word other=maybe_alias(output,y,p,q);
    if (other!=before || output!=stored) return false;
    output=x;
    const Word separate=disjoint(output,y,p,q);
    if (separate!=before || output!=stored) return false;
    const Word result=fixed_divide(x,y,p,t);
    const Word expected=(x/(y|1U))^(p*17U+t);
    if (result!=expected) return false;
    const Word one=x*23103U;
    const Word two=y*793U;
    const Word combined=one^two;
    const bool first=p*31U<t;
    counts.first+=static_cast<Word>(first);
    const Word chosen=choose_path(x,y,p,t);
    const Word selected=first?combined+7U:combined-9U;
    if (chosen!=selected) return false;
    const Word masked=(x*y+t)^(q*y+x);
    const bool second=p<t;
    counts.second+=static_cast<Word>(second);
    const Word worked=predicate_work(x,y,p,q,t);
    const Word decision=second?masked+7U:masked-9U;
    if (worked!=decision) return false;
    const Wide upper=static_cast<Wide>(p)<<32U;
    const Wide whole=upper|y;
    const Wide narrow=static_cast<Wide>(x*(q|1U));
    const Wide shifted=narrow_then_return(x,whole,q);
    const Wide expected_shift=(narrow*whole)>>(q%64U);
    if (shifted!=expected_shift) return false;
    output=x;
    const Word a=atom(output,y);
    if (a!=y-x || output!=x+y+7U) return false;
    output=x;
    const Word f=fence(output,y);
    if (output!=y+1U || f!=(y+1U)*y) return false;
    output=x;
    const Word z=opaque_asm(output,y);
    if (output!=y+1U || z!=(y+1U)*y) return false;
    const volatile Word source=x;
    const volatile Word addend=y;
    const Word read=ordered_read(source,addend,p);
    if (read!=(x+p)*y) return false;
    const std::array<Word,4> values{x,y,p,q};
    const Word i=t%4U;
    const Word active=guarded_load(values.data(),4U,i);
    if (active!=values[i]*17U) return false;
    const Word zero=guarded_load(nullptr,0U,t);
    const Word boundary=guarded_load(values.data(),4U,4U);
    if (zero || boundary) return false;
    ++counts.passed;
    return true;
}
} // namespace

int check() {
    constexpr std::array<Word,8> edges{0U,1U,2U,31U,63U,0x7fffffffU,0x80000000U,0xffffffffU};
    Counts counts{};
    for (const Word x : edges) {
        for (const Word y : edges) {
            for (const Word p : edges) {
                for (const Word q : edges) {
                    for (const Word t : edges) {
                        if (!test(x,y,p,q,t,counts)) return 1;
                    }
                }
            }
        }
    }
    Sequence values{};
    for (Word i=0;i<1000000U;++i) {
        const Word x=values.word();
        const Word y=values.word();
        const Word p=values.word();
        const Word q=values.word();
        const Word t=values.word();
        if (!test(x,y,p,q,t,counts)) return 2;
    }
    if (!counts.first || counts.first==counts.cases || !counts.second ||
        counts.second==counts.cases || counts.passed!=counts.cases) return 3;
    std::printf("{\"cases\":%u,\"choose_right\":%u,\"predicate_right\":%u,\"passed\":%u}\n",
        counts.cases,counts.first,counts.second,counts.passed);
    return 0;
}
} // namespace kernels

int main() {
    const int result=kernels::check();
    return result;
}
