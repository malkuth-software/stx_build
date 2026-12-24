// mir-core simd: `simd level` prints the hardware and the selected level's
// names; `simd find <byte-hex> <path>` prints the offset of the first byte
// of the file equal to the byte, by simd::first_byte, or "absent".

#include "commands.hpp"
#include "mir/core/simd.hpp"

namespace mir::core::tool {

namespace {

[[nodiscard]] int simd_usage() {
    return report_usage(literal("simd level | simd find <byte-hex> <path>"));
}

int simd_level() {
    LineStorage storage = {};
    Writer line = line_writer(storage);
    line.bytes(literal("hardware "));
    line.bytes(simd::level_name(simd::hardware_level()));
    line.bytes(literal("\nselected "));
    line.bytes(simd::level_name(simd::selected_level()));
    line.byte('\n');
    print(line);
    return 0;
}

int simd_find(Bytes byte_text, Bytes path) {
    Result<u64> value = parse_hexadecimal(byte_text);
    if (value.status != Status::ok || value.value > 0xff) {
        return report_failure(literal("the byte is one or two hexadecimal digits"));
    }
    Result<MappedFile> mapped = map_file(path);
    if (mapped.status != Status::ok) {
        return report_status(path, mapped.status);
    }
    MappedFile file = mapped.value;
    Bytes bytes = file.mapping.bytes;
    usize offset = simd::first_byte(bytes, static_cast<u8>(value.value));
    bool found = offset != bytes.count;
    unmap_file(file);
    LineStorage storage = {};
    Writer line = line_writer(storage);
    if (found) {
        line.unsigned_decimal(offset);
    } else {
        line.bytes(literal("absent"));
    }
    line.byte('\n');
    print(line);
    return 0;
}

} // namespace

int command_simd(Span<Bytes> arguments) {
    if (arguments.count == 1 && equal(arguments[0], literal("level"))) {
        return simd_level();
    }
    if (arguments.count == 3 && equal(arguments[0], literal("find"))) {
        return simd_find(arguments[1], arguments[2]);
    }
    return simd_usage();
}

} // namespace mir::core::tool
