// The tool mir-core: dispatches its first argument through one constant
// table of subcommands, one per MIR.Core module (tools/command_<module>.cpp),
// and defines what the commands share. With no argument or an unknown one it
// prints the table as its usage and exits with 2.

#include "commands.hpp"

namespace mir::core::tool {

namespace {

using CommandFunction = int (*)(Span<Bytes> arguments);

struct Command {
    const char* name;
    CommandFunction function;
    const char* form;   // the usage after "mir-core "
};

const Command commands[] = {
    {"base", command_base, "base hash <text>"},
    {"os", command_os, "os facts <path> | os list <directory>"},
    {"memory", command_memory, "memory arena <bytes> <count>"},
    {"containers", command_containers, "containers intern <word>..."},
    {"text", command_text, "text utf8 <path>"},
    {"simd", command_simd, "simd level | simd find <byte-hex> <path>"},
    {"hash", command_hash, "hash <path>..."},
    {"test", command_test, "test seed <u64> <count>"},
};

constexpr usize command_count = sizeof(commands) / sizeof(commands[0]);

// The bytes of a string literal held by pointer, without its terminator.
[[nodiscard]] Bytes terminated(const char* text) {
    usize count = 0;
    while (text[count] != 0) {
        count += 1;
    }
    Bytes bytes = {reinterpret_cast<const u8*>(text), count};
    return bytes;
}

void write_error(Bytes bytes) {
    Status written = os::write_err(bytes);
    static_cast<void>(written);  // standard error is the last place to report to
}

// "usage: mir-core <form>\n" for every command, in table order.
int print_usage() {
    for (usize index = 0; index != command_count; ++index) {
        write_error(literal("usage: mir-core "));
        write_error(terminated(commands[index].form));
        write_error(literal("\n"));
    }
    return 2;
}

} // namespace

Writer line_writer(LineStorage& storage) {
    MutableBytes into = {storage.bytes, sizeof(storage.bytes)};
    Writer writer = writer_over(into);
    return writer;
}

void print(const Writer& line) {
    Status written = os::write_out(line.written());
    if (written == Status::ok && line.truncated) {
        written = os::write_out(literal(" (cut)\n"));
    }
    if (written != Status::ok) {
        os::exit(1);
    }
}

int report_failure(Bytes message) {
    write_error(literal("mir-core: "));
    write_error(message);
    write_error(literal("\n"));
    return 1;
}

int report_status(Bytes what, Status status) {
    write_error(literal("mir-core: "));
    write_error(what);
    write_error(literal(": "));
    write_error(status_name(status));
    write_error(literal("\n"));
    return 1;
}

int report_usage(Bytes form) {
    write_error(literal("usage: mir-core "));
    write_error(form);
    write_error(literal("\n"));
    return 2;
}

Bytes status_name(Status status) {
    switch (status) {
    case Status::ok:
        return literal("ok");
    case Status::missing:
        return literal("missing");
    case Status::exists:
        return literal("exists");
    case Status::denied:
        return literal("denied");
    case Status::busy:
        return literal("busy");
    case Status::limit:
        return literal("limit");
    case Status::corrupt:
        return literal("corrupt");
    case Status::invalid:
        return literal("invalid");
    case Status::unsupported:
        return literal("unsupported");
    case Status::io:
        return literal("io");
    case Status::interrupted:
        return literal("interrupted");
    case Status::exhausted:
        return literal("exhausted");
    }
    return literal("unknown");
}

Result<u64> parse_decimal(Bytes text) {
    Result<u64> value = parse_unsigned(text, Base::decimal);
    return value;
}

Result<u64> parse_hexadecimal(Bytes text) {
    Result<u64> value = parse_unsigned(text, Base::hexadecimal);
    return value;
}

Result<MappedFile> map_file(Bytes path) {
    Result<os::File> opened = os::open(path, os::OpenMode::read);
    if (opened.status != Status::ok) {
        return failure<MappedFile>(opened.status);
    }
    os::File file = opened.value;
    Result<u64> size = os::size(file);
    if (size.status != Status::ok) {
        Status closed = os::close(file);
        static_cast<void>(closed);
        return failure<MappedFile>(size.status);
    }
    Result<os::Mapping> mapped = os::map_read(file, 0, static_cast<usize>(size.value));
    if (mapped.status != Status::ok) {
        Status closed = os::close(file);
        static_cast<void>(closed);
        return failure<MappedFile>(mapped.status);
    }
    MappedFile result = {file, mapped.value};
    return success(result);
}

void unmap_file(MappedFile& mapped) {
    Status unmapped = os::unmap(mapped.mapping);
    Status closed = os::close(mapped.file);
    static_cast<void>(unmapped);  // read-only: nothing is lost
    static_cast<void>(closed);
}

} // namespace mir::core::tool

int mir_main(mir::core::Span<mir::core::Bytes> arguments) {
    using namespace mir::core;
    if (arguments.count < 2) {
        int code = tool::print_usage();
        return code;
    }
    Bytes name = arguments[1];
    Result<Span<Bytes>> rest = arguments.slice(2, arguments.count - 2);
    for (usize index = 0; index != tool::command_count; ++index) {
        const tool::Command& command = tool::commands[index];
        if (equal(name, tool::terminated(command.name))) {
            int code = command.function(rest.value);
            return code;
        }
    }
    int code = tool::print_usage();
    return code;
}
