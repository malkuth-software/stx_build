#pragma once

// The tool mir-core: one subcommand per MIR.Core module, each exercising its
// module from the command line. Private to mir/core/tools. A module adds
// tools/command_<module>.cpp, its declaration here and one row of
// main.cpp's table; nothing else changes.
//
// Every command receives the arguments after its own name, writes its
// results to standard output (deterministic for the same inputs and the
// same machine, except where a command prints a fact of the machine) and
// returns 0 on success, 1 on a failure it has reported on standard error,
// and 2 after printing its usage on standard error when its arguments do not
// fit.

#include "mir/core/base.hpp"
#include "mir/core/os.hpp"
#include "mir/core/text.hpp"

namespace mir::core::tool {

int command_base(Span<Bytes> arguments);
int command_os(Span<Bytes> arguments);
int command_memory(Span<Bytes> arguments);
int command_containers(Span<Bytes> arguments);
int command_text(Span<Bytes> arguments);
int command_simd(Span<Bytes> arguments);
int command_hash(Span<Bytes> arguments);
int command_test(Span<Bytes> arguments);

// ---- Shared by the commands, defined in main.cpp -----------------------------

// The storage of one output line: room for a path and a little more. Owned
// by the command writing the line, for the time of the line.
struct LineStorage {
    u8 bytes[os::path_limit + 256];
};

// A writer at the start of `storage`.
[[nodiscard]] Writer line_writer(LineStorage& storage);

// Writes what `line` holds to standard output. A line that did not fit is
// written cut, followed by " (cut)". A failed write ends the process with
// code 1: there is nowhere left to report it.
void print(const Writer& line);

// Writes "mir-core: <message>\n" to standard error and returns 1.
[[nodiscard]] int report_failure(Bytes message);

// Writes "mir-core: <what>: <status name>\n" to standard error and returns 1.
[[nodiscard]] int report_status(Bytes what, Status status);

// Writes "usage: mir-core <form>\n" to standard error and returns 2.
[[nodiscard]] int report_usage(Bytes form);

// The lower-case name of `status` ("ok", "missing", ...).
[[nodiscard]] Bytes status_name(Status status);

// `text` as an unsigned decimal or hexadecimal number (`invalid`, `limit`
// as text's parse_unsigned).
[[nodiscard]] Result<u64> parse_decimal(Bytes text);
[[nodiscard]] Result<u64> parse_hexadecimal(Bytes text);

// A whole file mapped for reading: `file` stays open until unmap_file.
// Owned by the command that maps it, which unmaps it.
struct MappedFile {
    os::File file;
    os::Mapping mapping;
};

// Opens `path` and maps all of it; an empty file gives an empty mapping and
// no system mapping. On failure nothing stays open and the status says why.
[[nodiscard]] Result<MappedFile> map_file(Bytes path);

// Unmaps and closes `mapped`, whatever the results.
void unmap_file(MappedFile& mapped);

} // namespace mir::core::tool
