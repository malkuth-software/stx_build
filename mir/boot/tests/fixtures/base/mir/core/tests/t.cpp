#include "mir/core/b.hpp"
#include "mir/core/c.hpp"

extern "C" char* getenv(const char* name);

bool same_text(const char* left, const char* right) {
    int i = 0;
    while (left[i] != 0 && left[i] == right[i]) {
        i += 1;
    }
    return left[i] == right[i];
}

// Exit 0 when the sum is right; 2 when a runner variable is missing; 3 when
// MIR_SEEDBUILD_FAIL is set (proves --env); 4 when given --regenerate
// (proves its pass-through); 1 otherwise.
int main(int count, char** arguments) {
    const char* required[4] = {"MIR_TEST_DATA", "MIR_TEST_TMP", "MIR_CORPUS", "MIR_ORACLE"};
    for (int i = 0; i < 4; i += 1) {
        if (getenv(required[i]) == nullptr) {
            return 2;
        }
    }
    if (getenv("MIR_SEEDBUILD_FAIL") != nullptr) {
        return 3;
    }
    for (int i = 1; i < count; i += 1) {
        if (same_text(arguments[i], "--regenerate")) {
            return 4;
        }
    }
    int sum = core_b() + core_c() + core_zero() + core_one();
    int status = sum == 6 ? 0 : 1;
    return status;
}
