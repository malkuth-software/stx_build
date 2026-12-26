// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Link this consumer against the original and replacement component archives.
#include "clang/Basic/TokenKinds.h"
#include "llvm/ADT/SmallVector.h"

namespace {

struct CurrentSize {
  const llvm::SmallVectorImpl<unsigned> &Values;

  explicit operator unsigned() const {
    const unsigned Count = static_cast<unsigned>(Values.size());
    return Count;
  }
};

bool checkAppend() {
  llvm::SmallVector<unsigned, 8> Values{7U};
  Values.push_back(Values.front());
  Values.append(Values.begin(), Values.end());
  Values.append(2U, Values.front());
  const CurrentSize Observe{Values};
  Values.emplace_back(Observe);
  unsigned &Last = Values.emplace_back(23U);
  if (&Last != &Values.back())
    return false;
  Values.push_back(Values.back());
  const llvm::SmallVector<unsigned, 9> Expected{
      7U, 7U, 7U, 7U, 7U, 7U, 6U, 23U, 23U};
  const bool Same = Values == Expected;
  return Same;
}

bool checkSwap() {
  llvm::SmallVector<unsigned, 2> Left{11U, 13U};
  llvm::SmallVector<unsigned, 4> Right{31U, 37U, 41U, 43U};
  Left.swap(Right);
  const llvm::SmallVector<unsigned, 4> ExpectedLeft{31U, 37U, 41U, 43U};
  const llvm::SmallVector<unsigned, 2> ExpectedRight{11U, 13U};
  if (Left != ExpectedLeft || Right != ExpectedRight)
    return false;
  Left.swap(Right);
  const bool Restored = Left == ExpectedRight && Right == ExpectedLeft;
  return Restored;
}

} // namespace

int main() {
  if (!checkAppend())
    return 1;
  if (!checkSwap())
    return 2;
  if (!clang::tok::isAnnotation(clang::tok::annot_typename))
    return 3;
  if (clang::tok::isAnnotation(clang::tok::identifier))
    return 4;
  return 0;
}
