// mir-core memory: `memory arena <bytes> <count>` takes `count` blocks of
// `bytes` bytes (alignment 1) from a fresh arena bounded at bytes * count,
// and after each take whose running count is a power of two prints
// "<count> used <used> committed <range.committed>", showing the arena's
// commit steps.

#include "commands.hpp"
#include "mir/core/memory.hpp"

namespace mir::core::tool {

int command_memory(Span<Bytes> arguments) {
    if (arguments.count != 3 || !equal(arguments[0], literal("arena"))) {
        return report_usage(literal("memory arena <bytes> <count>"));
    }
    Result<u64> bytes = parse_decimal(arguments[1]);
    Result<u64> count = parse_decimal(arguments[2]);
    if (bytes.status != Status::ok || count.status != Status::ok) {
        return report_failure(literal("<bytes> and <count> are decimal numbers"));
    }
    Result<usize> bound = mul(static_cast<usize>(bytes.value), static_cast<usize>(count.value));
    if (bound.status != Status::ok) {
        return report_status(literal("bytes * count"), bound.status);
    }
    Result<Arena> created = arena_create(maximum(bound.value, static_cast<usize>(1)));
    if (created.status != Status::ok) {
        return report_status(literal("arena_create"), created.status);
    }
    Arena arena = created.value;
    for (u64 taken = 1; taken <= count.value; ++taken) {
        u8* block = arena.take(static_cast<usize>(bytes.value), 1);
        static_cast<void>(block);  // the storage is not written; only the arena's counts are shown
        if (is_power_of_two(taken)) {
            LineStorage storage = {};
            Writer line = line_writer(storage);
            line.unsigned_decimal(taken);
            line.bytes(literal(" used "));
            line.unsigned_decimal(arena.used);
            line.bytes(literal(" committed "));
            line.unsigned_decimal(arena.range.committed);
            line.byte('\n');
            print(line);
        }
    }
    arena.destroy();
    return 0;
}

} // namespace mir::core::tool
