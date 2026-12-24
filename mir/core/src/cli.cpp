// MIR.Core module 10, `cli`: the scanner, the two response-file splitters and
// the iterative expansion. The header's comments are the contract.

#include "mir/core/cli.hpp"
#include "mir/core/os.hpp"

namespace mir::core {

// ---- Scanning --------------------------------------------------------------------

namespace {

[[nodiscard]] Scanned scanned(ScanKind kind, u32 option_id, Bytes value) {
    Scanned item = {kind, option_id, value};
    return item;
}

[[nodiscard]] Result<Scanned> option_found(u32 option_id, Bytes value) {
    return success(scanned(ScanKind::option, option_id, value));
}

[[nodiscard]] Result<Scanned> option_refused(u32 option_id, Bytes argument) {
    return failure(Status::invalid, scanned(ScanKind::option, option_id, argument));
}

// The spec whose long name is exactly `name`, compared by length, then bytes;
// null when none (an empty name matches nothing).
[[nodiscard]] const OptionSpec* find_long(Span<const OptionSpec> specs, Bytes name) {
    if (name.count == 0) {
        return nullptr;
    }
    for (usize index = 0; index < specs.count; index += 1) {
        const OptionSpec& spec = specs[index];
        if (spec.long_name.count == name.count && equal(spec.long_name, name)) {
            return &spec;
        }
    }
    return nullptr;
}

[[nodiscard]] const OptionSpec* find_short(Span<const OptionSpec> specs, u8 name) {
    if (name == 0) {
        return nullptr;
    }
    for (usize index = 0; index < specs.count; index += 1) {
        const OptionSpec& spec = specs[index];
        if (spec.short_name == name) {
            return &spec;
        }
    }
    return nullptr;
}

void finish_argument(Scanner& scanner) {
    scanner.next_argument += 1;
    scanner.next_in_cluster = 0;
}

// The value of a `required` option that has none in its own argument: the
// next argument, or `invalid` naming `argument` when there is none. The
// current argument is already passed.
[[nodiscard]] Result<Scanned> take_following(Scanner& scanner, const OptionSpec& spec, Bytes argument) {
    if (scanner.next_argument >= scanner.arguments.count) {
        return option_refused(spec.id, argument);
    }
    Bytes value = scanner.arguments[scanner.next_argument];
    scanner.next_argument += 1;
    return option_found(spec.id, value);
}

// "--name", "--name=value": the name up to the first '='.
[[nodiscard]] Result<Scanned> scan_long(Scanner& scanner, Bytes argument) {
    finish_argument(scanner);
    Bytes body = {argument.data + 2, argument.count - 2};
    usize equals = 0;
    while (equals < body.count && body[equals] != '=') {
        equals += 1;
    }
    Bytes name = {body.data, equals};
    bool has_value = equals < body.count;
    Bytes value = {nullptr, 0};
    if (has_value) {
        value.data = body.data + equals + 1;
        value.count = body.count - equals - 1;
    }
    const OptionSpec* found = find_long(scanner.specs, name);
    if (found == nullptr) {
        return option_refused(unknown_option, argument);
    }
    const OptionSpec& spec = *found;
    switch (spec.value) {
    case OptionValue::none:
        if (has_value) {
            return option_refused(spec.id, argument);
        }
        return option_found(spec.id, value);
    case OptionValue::attached:
        if (!has_value) {
            return option_refused(spec.id, argument);
        }
        return option_found(spec.id, value);
    case OptionValue::required:
        if (has_value) {
            return option_found(spec.id, value);
        }
        return take_following(scanner, spec, argument);
    }
    trap(Fault::unreachable, MIR_SITE);
}

// The short option at `next_in_cluster` of the current argument.
[[nodiscard]] Result<Scanned> scan_cluster(Scanner& scanner) {
    Bytes argument = scanner.arguments[scanner.next_argument];
    usize offset = scanner.next_in_cluster;
    const OptionSpec* found = find_short(scanner.specs, argument[offset]);
    usize rest_offset = offset + 1;
    Bytes rest = {argument.data + rest_offset, argument.count - rest_offset};
    if (found == nullptr) {
        finish_argument(scanner);
        return option_refused(unknown_option, argument);
    }
    const OptionSpec& spec = *found;
    Bytes nothing = {nullptr, 0};
    switch (spec.value) {
    case OptionValue::none:
        if (rest.count != 0) {
            scanner.next_in_cluster = static_cast<u32>(rest_offset);
        } else {
            finish_argument(scanner);
        }
        return option_found(spec.id, nothing);
    case OptionValue::attached:
        finish_argument(scanner);
        if (rest.count == 0) {
            return option_refused(spec.id, argument);
        }
        return option_found(spec.id, rest);
    case OptionValue::required:
        finish_argument(scanner);
        if (rest.count != 0) {
            return option_found(spec.id, rest);
        }
        return take_following(scanner, spec, argument);
    }
    trap(Fault::unreachable, MIR_SITE);
}

[[nodiscard]] bool is_end_marker(Bytes argument) {
    return argument.count == 2 && argument[0] == '-' && argument[1] == '-';
}

} // namespace

Result<Scanned> Scanner::next() {
    if (next_in_cluster != 0) {
        return scan_cluster(*this);
    }
    if (!options_ended && next_argument < arguments.count && is_end_marker(arguments[next_argument])) {
        options_ended = true;
        next_argument += 1;
    }
    if (next_argument >= arguments.count) {
        Bytes nothing = {nullptr, 0};
        return failure(Status::missing, scanned(ScanKind::end, 0, nothing));
    }
    Bytes argument = arguments[next_argument];
    bool option_form = !options_ended && argument.count >= 2 && argument[0] == '-';
    if (!option_form) {
        next_argument += 1;
        return success(scanned(ScanKind::positional, 0, argument));
    }
    if (argument[1] == '-') {
        return scan_long(*this, argument);
    }
    next_in_cluster = 1;
    return scan_cluster(*this);
}

Scanner scanner_over(Span<const Bytes> arguments, Span<const OptionSpec> specs) {
    require(arguments.count <= 0xffffffff, MIR_SITE);
    Scanner scanner = {arguments, specs, 0, 0, false};
    return scanner;
}

// ---- Splitting -------------------------------------------------------------------

namespace {

enum class SplitState : u8 {
    between,        // outside any argument
    unquoted,       // inside an argument, outside quotes
    single_quoted,  // inside '...' (gnu only)
    double_quoted,  // inside "..."
};

[[nodiscard]] bool is_gnu_space(u8 byte) {
    return byte == ' ' || byte == '\t' || byte == '\n' || byte == '\v' || byte == '\f' || byte == '\r';
}

[[nodiscard]] bool is_windows_space(u8 byte) {
    return byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r';
}

// The unquoted bytes are written at `storage + written`; the current
// argument began at `start`.
struct SplitOutput {
    u8* storage;
    usize written;
    usize start;
};

void emit(SplitOutput& output, u8 byte) {
    output.storage[output.written] = byte;
    output.written += 1;
}

[[nodiscard]] Status finish(SplitOutput& output, Buffer<Bytes>& out) {
    Bytes argument = {output.storage + output.start, output.written - output.start};
    return out.push(argument);
}

// libiberty's buildargv as a state machine: a backslash escapes the next byte
// in every state; quotes of either kind toggle only their own kind.
[[nodiscard]] Status split_gnu(Bytes text, SplitOutput& output, Buffer<Bytes>& out) {
    SplitState state = SplitState::between;
    bool escaped = false;
    for (usize index = 0; index < text.count; index += 1) {
        u8 byte = text[index];
        if (escaped) {
            emit(output, byte);
            escaped = false;
            continue;
        }
        if (state == SplitState::between) {
            if (is_gnu_space(byte)) {
                continue;
            }
            output.start = output.written;
            state = SplitState::unquoted;
        }
        switch (state) {
        case SplitState::unquoted:
            if (is_gnu_space(byte)) {
                Status pushed = finish(output, out);
                if (pushed != Status::ok) {
                    return pushed;
                }
                state = SplitState::between;
            } else if (byte == '\\') {
                escaped = true;
            } else if (byte == '\'') {
                state = SplitState::single_quoted;
            } else if (byte == '"') {
                state = SplitState::double_quoted;
            } else {
                emit(output, byte);
            }
            break;
        case SplitState::single_quoted:
            if (byte == '\\') {
                escaped = true;
            } else if (byte == '\'') {
                state = SplitState::unquoted;
            } else {
                emit(output, byte);
            }
            break;
        case SplitState::double_quoted:
            if (byte == '\\') {
                escaped = true;
            } else if (byte == '"') {
                state = SplitState::unquoted;
            } else {
                emit(output, byte);
            }
            break;
        default:
            // `between` was left above.
            trap(Fault::unreachable, MIR_SITE);
        }
    }
    if (state == SplitState::single_quoted || state == SplitState::double_quoted) {
        return Status::invalid;
    }
    if (state == SplitState::unquoted) {
        return finish(output, out);
    }
    return Status::ok;
}

// The Microsoft C runtime's rules (2008 and later). A run of backslashes is
// measured once and resolved by the byte after it.
[[nodiscard]] Status split_windows(Bytes text, SplitOutput& output, Buffer<Bytes>& out) {
    SplitState state = SplitState::between;
    usize index = 0;
    while (index < text.count) {
        u8 byte = text[index];
        if (state == SplitState::between) {
            if (is_windows_space(byte)) {
                index += 1;
                continue;
            }
            output.start = output.written;
            state = SplitState::unquoted;
        }
        if (byte == '\\') {
            usize run = 0;
            while (index + run < text.count && text[index + run] == '\\') {
                run += 1;
            }
            usize after = index + run;
            bool before_quote = after < text.count && text[after] == '"';
            usize literal_count = run;
            if (before_quote) {
                literal_count = run >> 1;
            }
            for (usize copy_index = 0; copy_index < literal_count; copy_index += 1) {
                emit(output, '\\');
            }
            index = after;
            if (before_quote && (run & 1) != 0) {
                // An odd run escapes the quote.
                emit(output, '"');
                index = after + 1;
            }
            continue;
        }
        switch (state) {
        case SplitState::unquoted:
            if (is_windows_space(byte)) {
                Status pushed = finish(output, out);
                if (pushed != Status::ok) {
                    return pushed;
                }
                state = SplitState::between;
            } else if (byte == '"') {
                state = SplitState::double_quoted;
            } else {
                emit(output, byte);
            }
            index += 1;
            break;
        case SplitState::double_quoted:
            if (byte == '"') {
                bool doubled = index + 1 < text.count && text[index + 1] == '"';
                if (doubled) {
                    emit(output, '"');
                    index += 2;
                } else {
                    state = SplitState::unquoted;
                    index += 1;
                }
            } else {
                emit(output, byte);
                index += 1;
            }
            break;
        default:
            // `between` was left above; single quotes do not exist here.
            trap(Fault::unreachable, MIR_SITE);
        }
    }
    if (state == SplitState::double_quoted) {
        return Status::invalid;
    }
    if (state == SplitState::unquoted) {
        return finish(output, out);
    }
    return Status::ok;
}

} // namespace

Status split_response_text(Bytes text, ResponseQuoting quoting, Buffer<Bytes>& out, Arena& arena) {
    // The unquoted form of a text is never longer than the text.
    u8* storage = arena.take(text.count, 1);
    SplitOutput output = {storage, 0, 0};
    switch (quoting) {
    case ResponseQuoting::gnu:
        return split_gnu(text, output, out);
    case ResponseQuoting::windows:
        return split_windows(text, output, out);
    }
    trap(Fault::unreachable, MIR_SITE);
}

// ---- Expansion -------------------------------------------------------------------

namespace {

// One level of the expansion: the arguments being walked and the next one.
struct ExpansionFrame {
    Span<const Bytes> arguments;
    u32 position;
    u32 depth;
};

// The whole of an open file, read into `arena` after its size is checked
// against `bound`. The file is closed on every path; a close failure of a
// file only read changes nothing and is not reported.
[[nodiscard]] Result<Bytes> read_whole(os::File& file, u64 bound, Arena& arena) {
    Result<u64> size = os::size(file);
    if (size.status != Status::ok) {
        Status closed = os::close(file);
        (void)closed;
        return failure<Bytes>(size.status);
    }
    if (size.value > bound) {
        Status closed = os::close(file);
        (void)closed;
        return failure<Bytes>(Status::limit);
    }
    usize count = static_cast<usize>(size.value);
    u8* storage = arena.take(count, 1);
    usize filled = 0;
    while (filled < count) {
        MutableBytes into = {storage + filled, count - filled};
        Result<usize> read = os::read_at(file, static_cast<u64>(filled), into);
        if (read.status != Status::ok) {
            Status closed = os::close(file);
            (void)closed;
            return failure<Bytes>(read.status);
        }
        if (read.value == 0) {
            break;
        }
        filled += read.value;
    }
    Status closed = os::close(file);
    (void)closed;
    Bytes text = {storage, filled};
    return success(text);
}

// Appends `argument` to `out`, first copying it into `arena` when it is not
// there already (an argument of the outer command line).
[[nodiscard]] Status keep(Buffer<Bytes>& out, Bytes argument, bool from_outside, Arena& arena) {
    if (out.count == out.capacity) {
        return Status::limit;
    }
    Bytes kept = argument;
    if (from_outside) {
        u8* storage = arena.take(argument.count, 1);
        MutableBytes destination = {storage, argument.count};
        copy(destination, argument);
        kept.data = storage;
    }
    return out.push(kept);
}

} // namespace

Result<Span<Bytes>> expand_response_files(Span<const Bytes> arguments, ResponseQuoting quoting, ResponseLimits limits, Arena& arena) {
    require(limits.depth < 0xffffffffu && arguments.count <= 0xffffffff, MIR_SITE);
    Span<Bytes> nothing = {nullptr, 0};
    Buffer<Bytes> out = buffer_in<Bytes>(arena, limits.argument_bound);
    // The outer line and one frame per level: at most depth + 1 at once.
    WorkStack<ExpansionFrame> frames = work_stack_in<ExpansionFrame>(arena, limits.depth + 1);
    ExpansionFrame outer = {arguments, 0, 0};
    require(frames.push(outer) == Status::ok, MIR_SITE);
    for (;;) {
        Result<ExpansionFrame> top = frames.pop();
        if (top.status != Status::ok) {
            break;
        }
        ExpansionFrame frame = top.value;
        if (frame.position == frame.arguments.count) {
            continue;
        }
        Bytes argument = frame.arguments[frame.position];
        frame.position += 1;
        require(frames.push(frame) == Status::ok, MIR_SITE);

        bool names_file = argument.count >= 2 && argument[0] == '@';
        if (!names_file) {
            Status kept = keep(out, argument, frame.depth == 0, arena);
            if (kept != Status::ok) {
                return failure(kept, nothing);
            }
            continue;
        }
        Bytes path = {argument.data + 1, argument.count - 1};
        Result<os::File> opened = os::open(path, os::OpenMode::read);
        if (opened.status == Status::missing) {
            Status kept = keep(out, argument, frame.depth == 0, arena);
            if (kept != Status::ok) {
                return failure(kept, nothing);
            }
            continue;
        }
        if (opened.status != Status::ok) {
            return failure(opened.status, nothing);
        }
        os::File file = opened.value;
        if (frame.depth == limits.depth) {
            Status closed = os::close(file);
            (void)closed;
            return failure(Status::limit, nothing);
        }
        Result<Bytes> text = read_whole(file, limits.file_bytes_bound, arena);
        if (text.status != Status::ok) {
            return failure(text.status, nothing);
        }
        // Every argument takes at least one byte and is followed by at least
        // one separator, so a file of s bytes holds at most (s + 1) / 2.
        u64 most = (static_cast<u64>(text.value.count) + 1) / 2;
        u64 remaining = static_cast<u64>(out.capacity - out.count);
        u32 capacity = static_cast<u32>(minimum(most, remaining));
        Buffer<Bytes> file_arguments = buffer_in<Bytes>(arena, capacity);
        Status split = split_response_text(text.value, quoting, file_arguments, arena);
        if (split != Status::ok) {
            return failure(split, nothing);
        }
        Span<const Bytes> contents = {file_arguments.data, file_arguments.count};
        ExpansionFrame inner = {contents, 0, frame.depth + 1};
        require(frames.push(inner) == Status::ok, MIR_SITE);
    }
    return success(out.live());
}

} // namespace mir::core
