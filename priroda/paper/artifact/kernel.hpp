#pragma once

// The cross build uses no platform headers. Every input is valid for
// the duration of the call and can alias any other scalar input.
namespace issue {
using Word=unsigned int;
static_assert(sizeof(Word)==4U);
struct Tap { const Word& coefficient; };

extern "C" [[nodiscard]] Word issue_score(const Tap& tap,const Word& right,
                                          const Word& sample,const Word& origin,
                                          const Word& left) noexcept;
} // namespace issue
