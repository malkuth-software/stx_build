// mir-core os: `os facts <path>` prints the kind, size, identity and both
// times of a path (a link described, not followed); `os list <directory>`
// prints one entry name per line in the order os::list_directory returns
// (ascending by byte).

#include "commands.hpp"
#include "mir/core/memory.hpp"

namespace mir::core::tool {

namespace {

[[nodiscard]] int os_usage() {
    return report_usage(literal("os facts <path> | os list <directory>"));
}

[[nodiscard]] Bytes kind_name(os::FileKind kind) {
    switch (kind) {
    case os::FileKind::file:
        return literal("file");
    case os::FileKind::directory:
        return literal("directory");
    case os::FileKind::link:
        return literal("link");
    case os::FileKind::other:
        return literal("other");
    }
    return literal("unknown");
}

// kind <name>, size <bytes>, identity <volume> <node> (16 hexadecimal
// digits each), modified_ns and changed_ns (nanoseconds since 1970).
int os_facts(Bytes path) {
    Result<os::FileFacts> facts = os::facts(path);
    if (facts.status != Status::ok) {
        return report_status(path, facts.status);
    }
    LineStorage storage = {};
    Writer line = line_writer(storage);
    line.bytes(literal("kind "));
    line.bytes(kind_name(facts.value.kind));
    line.bytes(literal("\nsize "));
    line.unsigned_decimal(facts.value.size);
    line.bytes(literal("\nidentity "));
    line.hexadecimal(facts.value.identity.volume, 16, '0');
    line.byte(' ');
    line.hexadecimal(facts.value.identity.node, 16, '0');
    line.bytes(literal("\nmodified_ns "));
    line.signed_decimal(facts.value.modified_ns);
    line.bytes(literal("\nchanged_ns "));
    line.signed_decimal(facts.value.changed_ns);
    line.byte('\n');
    print(line);
    return 0;
}

// Listings that grow between the call that sizes them and the call that
// fills them are retried this many times.
constexpr u32 listing_attempts = 4;

// The arena bytes for `counts`: the name spans, the name bytes and slack for
// the spans' alignment; `limit` when not representable.
[[nodiscard]] Result<usize> listing_bytes(os::ListingCounts counts) {
    Result<usize> spans = mul(counts.names, static_cast<usize>(sizeof(Bytes)));
    if (spans.status != Status::ok) {
        return spans;
    }
    Result<usize> both = add(spans.value, counts.name_bytes);
    if (both.status != Status::ok) {
        return both;
    }
    Result<usize> total = add(both.value, static_cast<usize>(64));
    return total;
}

int os_list(Bytes path) {
    os::ListingStorage none = {{nullptr, 0}, {nullptr, 0}};
    Result<os::ListingCounts> sized = os::list_directory(path, none);
    for (u32 attempt = 0; attempt != listing_attempts; ++attempt) {
        if (sized.status == Status::ok) {
            // Only an empty directory fits the empty storage.
            return 0;
        }
        if (sized.status != Status::limit) {
            return report_status(path, sized.status);
        }
        Result<usize> bytes = listing_bytes(sized.value);
        if (bytes.status != Status::ok) {
            return report_status(path, bytes.status);
        }
        Result<Arena> created = arena_create(bytes.value);
        if (created.status != Status::ok) {
            return report_status(path, created.status);
        }
        Arena arena = created.value;
        Bytes* names = arena.take_array<Bytes>(sized.value.names);
        u8* name_bytes = arena.take(sized.value.name_bytes, 1);
        os::ListingStorage storage = {{name_bytes, sized.value.name_bytes}, {names, sized.value.names}};
        Result<os::ListingCounts> listed = os::list_directory(path, storage);
        if (listed.status == Status::ok) {
            for (usize index = 0; index != listed.value.names; ++index) {
                LineStorage line_storage = {};
                Writer line = line_writer(line_storage);
                line.bytes(names[index]);
                line.byte('\n');
                print(line);
            }
            arena.destroy();
            return 0;
        }
        arena.destroy();
        sized = listed;
    }
    return report_failure(literal("the directory kept growing while it was listed"));
}

} // namespace

int command_os(Span<Bytes> arguments) {
    if (arguments.count != 2) {
        return os_usage();
    }
    if (equal(arguments[0], literal("facts"))) {
        return os_facts(arguments[1]);
    }
    if (equal(arguments[0], literal("list"))) {
        return os_list(arguments[1]);
    }
    return os_usage();
}

} // namespace mir::core::tool
