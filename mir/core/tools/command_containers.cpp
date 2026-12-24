// mir-core containers: `containers intern <word>...` interns every word in
// argument order and prints "handle <ordinal> <word>" for each, then walks
// the Interner by cursor and prints "text <ordinal> <text>" in handle order.

#include "commands.hpp"
#include "mir/core/containers.hpp"

namespace mir::core::tool {

namespace {

struct WordTag {};

} // namespace

int command_containers(Span<Bytes> arguments) {
    if (arguments.count < 2 || !equal(arguments[0], literal("intern"))) {
        return report_usage(literal("containers intern <word>..."));
    }
    usize word_count = arguments.count - 1;
    usize byte_count = 0;
    for (usize index = 1; index != arguments.count; ++index) {
        Result<usize> sum = add(byte_count, arguments[index].count);
        if (sum.status != Status::ok) {
            return report_status(literal("word bytes"), sum.status);
        }
        byte_count = sum.value;
    }
    if (word_count > 0x70000000) {
        return report_status(literal("words"), Status::limit);
    }
    u32 symbol_bound = static_cast<u32>(word_count);
    u64 byte_bound = maximum(static_cast<u64>(byte_count), static_cast<u64>(1));
    Result<Interner<WordTag>> created = Interner<WordTag>::create(symbol_bound, byte_bound);
    if (created.status != Status::ok) {
        return report_status(literal("Interner::create"), created.status);
    }
    Interner<WordTag> interner = created.value;
    for (usize index = 1; index != arguments.count; ++index) {
        Bytes word = arguments[index];
        Result<Id<WordTag>> id = interner.intern(word);
        if (id.status != Status::ok) {
            interner.destroy();
            return report_status(word, id.status);
        }
        LineStorage storage = {};
        Writer line = line_writer(storage);
        line.bytes(literal("handle "));
        line.unsigned_decimal(id.value.ordinal);
        line.byte(' ');
        line.bytes(word);
        line.byte('\n');
        print(line);
    }
    Cursor<WordTag> cursor = interner.cursor();
    Id<WordTag> id = {0};
    while (cursor.next(id)) {
        LineStorage storage = {};
        Writer line = line_writer(storage);
        line.bytes(literal("text "));
        line.unsigned_decimal(id.ordinal);
        line.byte(' ');
        line.bytes(interner.text(id));
        line.byte('\n');
        print(line);
    }
    interner.destroy();
    return 0;
}

} // namespace mir::core::tool
