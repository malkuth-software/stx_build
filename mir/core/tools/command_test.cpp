// mir-core test: `test seed <u64> <count>` prints the first `count` outputs
// of generator_from_seed(<u64>), one per line in 16 lower-case hexadecimal
// digits.

#include "commands.hpp"
#include "mir/core/test.hpp"

namespace mir::core::tool {

int command_test(Span<Bytes> arguments) {
    if (arguments.count != 3 || !equal(arguments[0], literal("seed"))) {
        return report_usage(literal("test seed <u64> <count>"));
    }
    Result<u64> seed = parse_decimal(arguments[1]);
    Result<u64> count = parse_decimal(arguments[2]);
    if (seed.status != Status::ok || count.status != Status::ok) {
        return report_failure(literal("<u64> and <count> are decimal numbers"));
    }
    Generator generator = generator_from_seed(seed.value);
    for (u64 index = 0; index != count.value; ++index) {
        LineStorage storage = {};
        Writer line = line_writer(storage);
        line.hexadecimal(generator.next(), 16, '0');
        line.byte('\n');
        print(line);
    }
    return 0;
}

} // namespace mir::core::tool
