#include "mir/core/b.hpp"
#include "mir/core/c.hpp"

extern "C" char* getenv(const char* name);

int main() {
    if (getenv("MIR_TEST_DATA") == nullptr || getenv("MIR_TEST_TMP") == nullptr) {
        return 2;
    }
    int sum = core_b() + core_c() + core_zero();
    int status = sum == 5 ? 0 : 1;
    return status;
}
