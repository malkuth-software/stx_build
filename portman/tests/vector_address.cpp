// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Build the same source with each variant of llvm/ADT/SmallVector.h.
// No callback modifies the destination or depends on argument order.
#include "llvm/ADT/SmallVector.h"

#include <memory>
#include <type_traits>

namespace {

enum class Choice : unsigned { first, alternate };

constexpr Choice Alternate = Choice::alternate;

const Choice *operator&(const Choice &) noexcept {
  return std::addressof(Alternate);
}

struct Source {
  unsigned Value;
  unsigned *Calls;
};

static_assert(std::is_trivially_copyable_v<Source>);

constexpr Source Substitute{91U, nullptr};

const Source *operator&(const Source &Input) noexcept {
  if (Input.Calls != nullptr)
    ++*Input.Calls;
  return std::addressof(Substitute);
}

bool checkClassPush() {
  unsigned Calls = 0;
  const Source Input{17U, &Calls};
  llvm::SmallVector<Source, 2> Values{};
  Values.push_back(Input);
  const bool Same = Calls == 1 && Values.size() == 1 &&
                    Values.front().Value == Substitute.Value &&
                    Values.front().Calls == nullptr;
  return Same;
}

bool checkScalars() {
  llvm::SmallVector<unsigned, 6> Values{};
  Values.push_back(4U);
  Values.append(2U, Values.front());
  const unsigned Extra[2] = {9U, 10U};
  Values.append(Extra, Extra + 2);
  Values.push_back(Values.back());
  const llvm::SmallVector<unsigned, 6> Expected{4U, 4U, 4U, 9U, 10U, 10U};
  if (Values != Expected)
    return false;

  llvm::SmallVector<const unsigned *, 2> Pointers{};
  Pointers.push_back(Extra);
  Pointers.append(1U, Pointers.front());
  const bool Same = Pointers.size() == 2 && Pointers[0] == Extra &&
                    Pointers[1] == Extra;
  return Same;
}

bool checkEnumFill() {
  llvm::SmallVector<Choice, 2> Values{};
  // reserveForParamAndGetAddress uses the free operator& even with spare
  // capacity. The selected constant must supply the value for the fill.
  Values.append(1U, Choice::first);
  const bool Same = Values.size() == 1 && Values.front() == Choice::alternate;
  return Same;
}

} // namespace

int main() {
  if (!checkScalars())
    return 1;
  if (!checkClassPush())
    return 2;
  if (!checkEnumFill())
    return 3;
  return 0;
}
