#include "mir/core/c.hpp"

int main() {
    int status = core_c() == 3 ? 0 : 1;
    return status;
}
