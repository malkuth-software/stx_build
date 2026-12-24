#pragma once

// MIR.Core module 10, `cli`: command-line scanning and response files. Every
// MIR tool, and the `mir` driver that accepts Clang's command lines as build
// systems write them, reads its arguments through this. Scanning allocates
// nothing and decides each argument once. Response-file expansion is the one
// part that reads files and writes storage, all of it in the caller's arena.
//
// Nothing here is synchronized. A Scanner is used by the thread that owns it.
// The splitting and expansion functions may be called from any thread that
// owns the arena it passes.

#include "mir/core/base.hpp"
#include "mir/core/containers.hpp"
#include "mir/core/memory.hpp"

namespace mir::core {

// ---- Scanning --------------------------------------------------------------------

enum class OptionValue : u8 {
    none,       // a flag
    required,   // --name=value, --name value, -nvalue, -n value
    attached,   // only --name=value or -nvalue (Clang's joined forms such as -Ipath, -DX=1); a following argument is never taken
};

// One option the scanner recognizes. `long_name` without the leading "--" (empty for none);
// `short_name` the byte after "-" (0 for none). `id` is returned to the caller unchanged.
// A long name never contains '='. Specs are a fixed table of the tool, a few
// hundred at most: each option argument is matched against them linearly, so
// a scan costs at most specs x arguments comparisons and builds no table.
struct OptionSpec {
    Bytes long_name;
    u8 short_name;
    OptionValue value;
    u32 id;
};

// The option_id the scanner reports for an option that matches no spec.
inline constexpr u32 unknown_option = 0xffffffff;

enum class ScanKind : u8 { option, positional, end };

struct Scanned {
    ScanKind kind;
    u32 option_id;   // for `option`
    Bytes value;     // the option's value, or the positional argument; a borrow of the arguments
};

// Scans arguments in order. `arguments` excludes the program name. After "--" every argument is
// positional. A single "-" is positional. Short options cluster ("-abc" is -a -b -c) until one that
// takes a value, which takes the rest of the cluster or, for `required`, the next argument. A long
// option matches only its full name. The scanner holds borrows of `arguments` and `specs`, which must
// outlive it, and allocates nothing.
// The first "--" is not returned; a later one is positional. An argument is
// an option when it has at least two bytes and starts with '-'. A `required`
// option takes the next argument as its value whatever it looks like (as
// getopt does). A flag's value is empty. At most 2^32 - 1 arguments.
struct Scanner {
    Span<const Bytes> arguments;
    Span<const OptionSpec> specs;
    u32 next_argument;
    u32 next_in_cluster;   // offset inside a short cluster, 0 when none
    bool options_ended;
    // The next item; `missing` at the end of the arguments (kind `end`). On `invalid` (an unknown
    // option, a missing value, a value given to a flag) `value` holds the offending argument and the
    // scanner has moved past it, so the caller may report and continue or stop.
    // On `invalid` the kind is `option` and option_id is the matched spec's id,
    // or unknown_option. An unknown byte in a short cluster skips the rest of
    // its cluster. At the end every later call is `missing` again.
    [[nodiscard]] Result<Scanned> next();
};
[[nodiscard]] Scanner scanner_over(Span<const Bytes> arguments, Span<const OptionSpec> specs);

// ---- Response files --------------------------------------------------------------

enum class ResponseQuoting : u8 {
    gnu,       // libiberty's buildargv: whitespace separates; '...' and "..." quote; backslash escapes the next byte everywhere
    windows,   // the Microsoft C runtime's rules: whitespace separates; "..." quotes; 2n backslashes before a quote give n and a quote toggles; 2n+1 give n and a literal quote; backslashes elsewhere are literal; "" inside quotes gives one quote
};
// gnu: the whitespace bytes are space, tab, LF, VT, FF and CR (libiberty's
// ISSPACE); a backslash at the very end is dropped, as buildargv drops it.
// windows: the whitespace bytes are space, tab, CR and LF (LLVM's
// TokenizeWindowsCommandLine, which treats line ends of response files as
// separators); "" inside quotes stays inside the quotes (the 2008 runtime).
// Under both, a text of whitespace alone holds no argument (libiberty's
// expandargv), and a NUL byte is an ordinary byte.

struct ResponseLimits {
    u32 depth;            // nested @file levels allowed (the outer command line is depth 0)
    u32 argument_bound;   // total arguments after expansion
    u64 file_bytes_bound; // bytes of any one response file
};

// Splits response-file text into arguments under `quoting`, appending borrows of storage taken from
// `arena` (the unquoted forms need fresh bytes) to `out`. `limit` when `out` is full; `invalid` for an
// unterminated quote.
// Takes one block of text.count bytes from `arena` (trapping as Arena::take)
// and writes every argument's unquoted bytes into it. On failure `out` holds
// the arguments appended before it.
[[nodiscard]] Status split_response_text(Bytes text, ResponseQuoting quoting, Buffer<Bytes>& out, Arena& arena);

// Replaces every argument "@path" (path non-empty) by the arguments of the file at `path`, read with
// os, split by `quoting`, expanded in turn up to `limits.depth` levels; the result keeps order. A
// path is used as written (relative paths from the current directory, as Clang and GCC do). The
// returned span and every argument in it are in `arena`. Failures name what failed: `missing` or the
// os status for an unreadable file (an "@" argument naming a missing file is kept literally, as GCC and
// Clang keep it), `limit` for depth, argument count or file size, `invalid` for a bad quote. Expansion
// is iterative over a WorkStack, never recursive.
// Arguments of the outer command line are copied into `arena`. The output's
// argument_bound slots and the WorkStack's depth + 1 frames are taken from
// `arena` first, then each file's text, the unquoted bytes and its arguments;
// everything traps as Arena::take when the arena cannot hold it. A file
// that cannot be read for a reason other than its absence returns the os
// status. On failure the value is an empty span and what was taken stays in
// the arena. `limits.depth` must be below 2^32 - 1 and the outer arguments
// fewer than 2^32.
[[nodiscard]] Result<Span<Bytes>> expand_response_files(Span<const Bytes> arguments, ResponseQuoting quoting, ResponseLimits limits, Arena& arena);

} // namespace mir::core
