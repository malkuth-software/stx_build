// mir-core base: `base hash <text>` prints table_hash of the argument's
// bytes in 16 lower-case hexadecimal digits.

#include "commands.hpp"

namespace mir::core::tool {

int command_base(Span<Bytes> arguments) {
    if (arguments.count != 2 || !equal(arguments[0], literal("hash"))) {
        return report_usage(literal("base hash <text>"));
    }
    u64 value = table_hash(arguments[1]);
    LineStorage storage = {};
    Writer line = line_writer(storage);
    line.hexadecimal(value, 16, '0');
    line.byte('\n');
    print(line);
    return 0;
}

} // namespace mir::core::tool
