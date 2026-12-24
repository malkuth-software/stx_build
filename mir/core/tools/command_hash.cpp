// mir-core hash: `hash <path>...` prints, for each file in argument order,
// its 32-byte digest in lower-case hexadecimal, two spaces and the path, as
// b3sum prints by default. Each file is read through one mapping; an empty
// file maps nothing. A file that cannot be read is reported and the rest are
// still hashed; the result is then 1.

#include "commands.hpp"
#include "mir/core/hash.hpp"

namespace mir::core::tool {

int command_hash(Span<Bytes> arguments) {
    if (arguments.count == 0) {
        return report_usage(literal("hash <path>..."));
    }
    int result = 0;
    for (usize index = 0; index != arguments.count; ++index) {
        Bytes path = arguments[index];
        Result<MappedFile> mapped = map_file(path);
        if (mapped.status != Status::ok) {
            result = report_status(path, mapped.status);
            continue;
        }
        MappedFile file = mapped.value;
        Digest value = digest(file.mapping.bytes);
        unmap_file(file);
        LineStorage storage = {};
        Writer line = line_writer(storage);
        for (usize byte = 0; byte != sizeof(value.bytes); ++byte) {
            line.hexadecimal(value.bytes[byte], 2, '0');
        }
        line.bytes(literal("  "));
        line.bytes(path);
        line.byte('\n');
        print(line);
    }
    return result;
}

} // namespace mir::core::tool
