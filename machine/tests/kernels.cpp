// Freestanding C++20 fixtures. The restrict version is called only on
// distinct storage. The ordinary version deliberately accepts aliasing.
#include "kernels.hpp"

namespace kernels {
extern "C" Word maybe_alias(Word& out,const Word& in,const Word a,const Word b) noexcept {
    const Word v=a*b+7U;
    out=v;
    const Word w=in;
    const Word result=(w^b)*v;
    return result;
}

extern "C" Word disjoint(Word& __restrict out,const Word& __restrict in,
                          const Word a,const Word b) noexcept {
    const Word v=a*b+7U;
    out=v;
    const Word w=in;
    const Word result=(w^b)*v;
    return result;
}

extern "C" Word fixed_divide(const Word& a,const Word& b,const Word& c,const Word bias) noexcept {
    const Word denominator=b|1U;
    const Word quotient=a/denominator;
    const Word residual=c*17U+bias;
    const Word result=quotient^residual;
    return result;
}

extern "C" Word choose_path(const Word& x,const Word& y,const Word& p,const Word threshold) noexcept {
    const Word a=x*23103U;
    const Word b=y*793U;
    const Word combined=a^b;
    const Word gate=p*31U;
    if (gate<threshold) return right_path(combined);
    return left_path(combined);
}

extern "C" Word predicate_work(const Word& x,const Word& y,const Word& p,
                               const Word& q,const Word threshold) noexcept {
    const Word a=x*y+threshold;
    const Word b=q*y+x;
    const Word combined=a^b;
    if (p<threshold) return right_path(combined);
    return left_path(combined);
}

extern "C" Wide narrow_then_return(const Word& x,const Wide& y,const Word shift) noexcept {
    const Word item=x*(shift|1U);
    const Wide product=static_cast<Wide>(item)*y;
    const Wide result=product>>(shift&63U);
    return result;
}

extern "C" Word atom(Word& x,const Word& y) noexcept {
    const Word before=y+7U;
    const Word prior=__atomic_fetch_add(&x,before,__ATOMIC_SEQ_CST);
    const Word delta=y-prior;
    return delta;
}

extern "C" Word fence(Word& x,const Word& y) noexcept {
    x=y+1U;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    const Word result=x*y;
    return result;
}

extern "C" Word opaque_asm(Word& x,const Word& y) noexcept {
    x=y+1U;
    __asm__ volatile("" : : : "memory");
    const Word result=x*y;
    return result;
}

extern "C" Word ordered_read(const volatile Word& a,const volatile Word& b,
                              const Word v) noexcept {
    const Word first=a;
    const Word second=b;
    const Word result=(first+v)*second;
    return result;
}

extern "C" Word guarded_load(const Word* values,const Word count,const Word i) noexcept {
    if (i>=count) return 0U;
    const Word result=values[i]*17U;
    return result;
}
} // namespace kernels
