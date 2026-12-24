// MIR.Boot seed: the static launcher of one seed program (mir/boot/SEED.md).
//
// install.sh builds it once per wrapped name N with the seed itself, from a
// copy in an empty directory so that no path of this checkout is embedded:
//   clang++ --target=x86_64-unknown-linux-gnu -resource-dir=<seed>/llvm/lib/clang/23
//       -std=c++20 -O2 -ffreestanding -nostdinc -nostdinc++ -fno-exceptions -fno-rtti
//       -fno-stack-protector -fno-pic -fno-asynchronous-unwind-tables
//       -Wall -Wextra -Werror -DMIR_WRAPPED='"N"' -c wrapper.cpp -o N.o
//   ld.lld -static --build-id=none -o <seed>/bin/N N.o
//
// <seed>/bin/N replaces itself, by one execve, with
//   <seed>/lib/ld-linux-x86-64.so.2 --library-path <seed>/lib
//       --argv0 <seed>/bin/N <seed>/llvm/bin/N <its own arguments, in order>
// in the environment PATH=/usr/bin:/bin followed by every MIR_*, ASAN_OPTIONS
// and QEMU_LD_PREFIX variable it was given, in the order given; nothing else
// of the caller's environment passes. <seed> is the directory two levels
// above the program's own path, read from /proc/self/exe, so the seed works
// wherever it is unpacked. The program includes no header, links no library
// and calls the kernel directly, so that it starts where no shared library
// is reachable at all. x86-64 Linux only.
//
// Failure: an argument or environment list beyond its capacity, an
// unreadable or unexpected own path, or a failed execve writes one line to
// standard error and exits with status 127; nothing else is left behind.

#ifndef MIR_WRAPPED
#error "MIR_WRAPPED must name the wrapped program as a string literal"
#endif

using usize = unsigned long;
using isize = long;

namespace {

// Linux x86-64 system call numbers.
constexpr isize system_write = 1;
constexpr isize system_execve = 59;
constexpr isize system_readlink = 89;
constexpr isize system_exit_group = 231;

constexpr isize standard_error = 2;
constexpr int failure_status = 127;

// PATH_MAX bounds the program's own path; the four derived paths are each
// the seed root plus a fixed suffix and the wrapped name.
constexpr usize self_capacity = 4096;
constexpr usize text_capacity = 4 * 4096 + 1024;
// Pointers for the new argument list and the new environment together. The
// kernel bounds both lists to a quarter of the stack limit, by default
// 2 MiB, and each entry costs at least two bytes and a pointer, so 2^18
// entries cover the default limit.
constexpr usize slot_capacity = usize(1) << 18;
// The words that precede the program's own arguments: the loader, its two
// options with their values, and the program.
constexpr usize launcher_words = 6;
// The slots besides the launcher words, the arguments and the environment:
// the two closing nulls and PATH.
constexpr usize fixed_slots = 3;

const char wrapped_name[] = MIR_WRAPPED;
const char path_value[] = "PATH=/usr/bin:/bin";

// Static storage, zero until written; the launcher runs once and never frees.
char self_path[self_capacity];
char text[text_capacity];
const char* slots[slot_capacity];

isize system_call1(isize number, isize a) {
    isize result = 0;
    asm volatile("syscall" : "=a"(result) : "a"(number), "D"(a) : "rcx", "r11", "memory");
    return result;
}

isize system_call3(isize number, isize a, isize b, isize c) {
    isize result = 0;
    asm volatile("syscall" : "=a"(result) : "a"(number), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return result;
}

isize as_word(const void* pointer) {
    isize word = reinterpret_cast<isize>(pointer);
    return word;
}

usize length(const char* string) {
    usize count = 0;
    while (string[count] != 0) {
        count += 1;
    }
    return count;
}

bool starts_with(const char* string, const char* prefix) {
    usize i = 0;
    while (prefix[i] != 0) {
        if (string[i] != prefix[i]) {
            return false;
        }
        i += 1;
    }
    return true;
}

bool equal_span(const char* a, usize count, const char* b) {
    for (usize i = 0; i < count; i += 1) {
        if (b[i] == 0 || a[i] != b[i]) {
            return false;
        }
    }
    return b[count] == 0;
}

void write_all(const char* bytes, usize count) {
    usize written = 0;
    while (written < count) {
        isize result = system_call3(system_write, standard_error, as_word(bytes + written), isize(count - written));
        if (result <= 0) {
            return;
        }
        written += usize(result);
    }
}

void write_string(const char* string) {
    write_all(string, length(string));
}

void write_decimal(usize value) {
    char digits[24];
    usize count = 0;
    do {
        digits[sizeof(digits) - 1 - count] = char('0' + value % 10);
        value /= 10;
        count += 1;
    } while (value != 0);
    write_all(digits + sizeof(digits) - count, count);
}

// Writes "mir seed wrapper N: <message> <detail> (error <code>)" and exits.
// A code of zero is omitted.
[[noreturn]] void refuse(const char* message, const char* detail, usize code) {
    write_string("mir seed wrapper ");
    write_string(wrapped_name);
    write_string(": ");
    write_string(message);
    if (detail[0] != 0) {
        write_string(" ");
        write_string(detail);
    }
    if (code != 0) {
        write_string(" (error ");
        write_decimal(code);
        write_string(")");
    }
    write_string("\n");
    for (;;) {
        system_call1(system_exit_group, failure_status);
    }
}

// An append-only cursor over `text`; each finished string is null-terminated.
struct TextCursor {
    usize count;
};

void append(TextCursor& cursor, const char* bytes, usize count) {
    if (count > text_capacity - 1 - cursor.count) {
        refuse("derived paths exceed the text capacity", "", 0);
    }
    for (usize i = 0; i < count; i += 1) {
        text[cursor.count + i] = bytes[i];
    }
    cursor.count += count;
}

// Appends root, suffix and, when given, the wrapped name, closes the string
// and returns its start.
const char* derive(TextCursor& cursor, usize root_count, const char* suffix, bool with_name) {
    const char* start = text + cursor.count;
    append(cursor, self_path, root_count);
    append(cursor, suffix, length(suffix));
    if (with_name) {
        append(cursor, wrapped_name, length(wrapped_name));
    }
    append(cursor, "", 1);
    return start;
}

// The index of the last '/' before `end`, or `end` when there is none.
usize last_slash(usize end) {
    usize i = end;
    while (i > 0) {
        i -= 1;
        if (self_path[i] == '/') {
            return i;
        }
    }
    return end;
}

bool passes(const char* entry) {
    bool kept = starts_with(entry, "MIR_") || starts_with(entry, "ASAN_OPTIONS=") ||
                starts_with(entry, "QEMU_LD_PREFIX=");
    return kept;
}

} // namespace

// The process entry, called by _start with the initial stack pointer: the
// argument count, the argument pointers and a null, the environment pointers
// and a null.
extern "C" [[noreturn]] void mir_wrapper_start(const isize* stack) {
    usize argument_count = usize(stack[0]);
    const char* const* arguments = reinterpret_cast<const char* const*>(stack + 1);
    const char* const* environment = arguments + argument_count + 1;

    // The own path, <seed>/bin/<name>.
    isize read = system_call3(system_readlink, as_word("/proc/self/exe"), as_word(self_path), isize(self_capacity - 1));
    if (read < 0) {
        refuse("cannot read", "/proc/self/exe", usize(-read));
    }
    if (read == 0 || usize(read) >= self_capacity - 1) {
        refuse("/proc/self/exe is empty or too long", "", 0);
    }
    usize self_count = usize(read);
    self_path[self_count] = 0;
    usize name_slash = last_slash(self_count);
    usize bin_slash = name_slash == self_count ? self_count : last_slash(name_slash);
    if (name_slash == self_count || bin_slash == name_slash || bin_slash == 0) {
        refuse("is not at <seed>/bin/<name>:", self_path, 0);
    }
    if (!equal_span(self_path + bin_slash + 1, name_slash - bin_slash - 1, "bin")) {
        refuse("is not in a bin directory:", self_path, 0);
    }
    if (!equal_span(self_path + name_slash + 1, self_count - name_slash - 1, wrapped_name)) {
        refuse("is installed under another name:", self_path, 0);
    }
    usize root_count = bin_slash;

    TextCursor cursor = {.count = 0};
    const char* loader = derive(cursor, root_count, "/lib/ld-linux-x86-64.so.2", false);
    const char* library = derive(cursor, root_count, "/lib", false);
    const char* argument_zero = derive(cursor, root_count, "/bin/", true);
    const char* program = derive(cursor, root_count, "/llvm/bin/", true);

    // The new argument list: the launcher words, then the program's own
    // arguments after its name, then a null; then the new environment.
    usize own_arguments = argument_count > 0 ? argument_count - 1 : 0;
    usize environment_count = 0;
    while (environment[environment_count] != nullptr) {
        environment_count += 1;
    }
    if (environment_count > slot_capacity - launcher_words - fixed_slots ||
        own_arguments > slot_capacity - launcher_words - fixed_slots - environment_count) {
        refuse("too many arguments and environment entries", "", 0);
    }
    usize next = 0;
    slots[next] = loader;
    slots[next + 1] = "--library-path";
    slots[next + 2] = library;
    slots[next + 3] = "--argv0";
    slots[next + 4] = argument_zero;
    slots[next + 5] = program;
    next += launcher_words;
    for (usize i = 1; i < argument_count; i += 1) {
        slots[next] = arguments[i];
        next += 1;
    }
    slots[next] = nullptr;
    next += 1;
    usize environment_start = next;
    slots[next] = path_value;
    next += 1;
    for (usize i = 0; i < environment_count; i += 1) {
        if (passes(environment[i])) {
            slots[next] = environment[i];
            next += 1;
        }
    }
    slots[next] = nullptr;

    isize result = system_call3(system_execve, as_word(loader), as_word(slots), as_word(slots + environment_start));
    refuse("cannot execute", loader, usize(-result));
}

// The compiler may lower a copy or a fill to these even in a freestanding
// program; with -ffreestanding it does not lower their own loops to calls.
extern "C" void* memcpy(void* destination, const void* source, usize count) {
    char* to = static_cast<char*>(destination);
    const char* from = static_cast<const char*>(source);
    for (usize i = 0; i < count; i += 1) {
        to[i] = from[i];
    }
    return destination;
}

extern "C" void* memset(void* destination, int value, usize count) {
    char* to = static_cast<char*>(destination);
    for (usize i = 0; i < count; i += 1) {
        to[i] = char(value);
    }
    return destination;
}

// The entry point: clear the frame pointer, pass the initial stack pointer,
// align the stack to 16 bytes for the call.
asm(".text\n"
    ".globl _start\n"
    ".type _start, @function\n"
    "_start:\n"
    "    xorl %ebp, %ebp\n"
    "    movq %rsp, %rdi\n"
    "    andq $-16, %rsp\n"
    "    callq mir_wrapper_start\n"
    "    ud2\n"
    ".size _start, . - _start\n");
