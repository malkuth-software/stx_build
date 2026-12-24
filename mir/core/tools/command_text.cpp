// mir-core text: `text utf8 <path>` decodes the file from its start with
// utf8_decode and prints "valid", or "ill-formed at byte <offset>" for the
// first sequence that does not decode. utf8_valid must agree; a disagreement
// is reported as a failure.

#include "commands.hpp"

namespace mir::core::tool {

int command_text(Span<Bytes> arguments) {
    if (arguments.count != 2 || !equal(arguments[0], literal("utf8"))) {
        return report_usage(literal("text utf8 <path>"));
    }
    Bytes path = arguments[1];
    Result<MappedFile> mapped = map_file(path);
    if (mapped.status != Status::ok) {
        return report_status(path, mapped.status);
    }
    MappedFile file = mapped.value;
    Bytes bytes = file.mapping.bytes;
    usize offset = 0;
    bool decoded = true;
    while (decoded && offset != bytes.count) {
        Text rest = {bytes.data + offset, bytes.count - offset};
        Result<Scalar> scalar = utf8_decode(rest);
        if (scalar.status == Status::ok) {
            offset += scalar.value.length;
        } else {
            decoded = false;
        }
    }
    bool valid = utf8_valid(bytes);
    unmap_file(file);
    if (valid != decoded) {
        return report_failure(literal("utf8_valid and utf8_decode disagree"));
    }
    LineStorage storage = {};
    Writer line = line_writer(storage);
    if (decoded) {
        line.bytes(literal("valid"));
    } else {
        line.bytes(literal("ill-formed at byte "));
        line.unsigned_decimal(offset);
    }
    line.byte('\n');
    print(line);
    return 0;
}

} // namespace mir::core::tool
