#pragma once
#include <stdint.h>
namespace kernels {
using Word=uint32_t;
using Wide=uint64_t;
static_assert(sizeof(Word)==4U && sizeof(Wide)==8U);

extern "C" Word maybe_alias(Word& out,const Word& in,const Word a,const Word b) noexcept;
extern "C" Word disjoint(Word& __restrict out,const Word& __restrict in,
                          const Word a,const Word b) noexcept;
extern "C" Word fixed_divide(const Word& a,const Word& b,const Word& c,const Word bias) noexcept;
extern "C" Word right_path(Word value) noexcept;
extern "C" Word left_path(Word value) noexcept;
extern "C" Word choose_path(const Word& x,const Word& y,const Word& p,const Word threshold) noexcept;
extern "C" Word predicate_work(const Word& x,const Word& y,const Word& p,
                               const Word& q,const Word threshold) noexcept;
extern "C" Wide narrow_then_return(const Word& x,const Wide& y,const Word shift) noexcept;
extern "C" Word atom(Word& x,const Word& y) noexcept;
extern "C" Word fence(Word& x,const Word& y) noexcept;
extern "C" Word opaque_asm(Word& x,const Word& y) noexcept;
extern "C" Word ordered_read(const volatile Word& a,const volatile Word& b,
                              const Word v) noexcept;
extern "C" Word guarded_load(const Word* values,const Word count,const Word i) noexcept;
} // namespace kernels
