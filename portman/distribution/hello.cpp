// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// External SDK and libc++ consumer. The compiler's STX allocator must stay private.
#include <vector>

int main() {
    const std::vector<unsigned> values{13U, 9U, 20U};
    unsigned sum = 0;
    for (const unsigned value : values)
        sum += value;
    const int status = sum == 42U ? 0 : 1;
    return status;
}
