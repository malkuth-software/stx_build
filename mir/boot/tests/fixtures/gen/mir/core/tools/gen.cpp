// Fixture generator. Arguments: <literals...> --in <inputs...> --out
// <outputs...>. The first input's first word chooses the behaviour: "fail"
// exits 1, "missing" leaves the last output unwritten, "extra" also writes
// extra.txt; anything else writes every output.

extern "C" {
int open(const char* path, int flags, ...);
int close(int descriptor);
long read(int descriptor, void* buffer, unsigned long count);
long write(int descriptor, const void* buffer, unsigned long count);
}

using u32 = __UINT32_TYPE__;

constexpr int open_read_only = 00;              // O_RDONLY
constexpr int open_write_create = 01 | 0100 | 01000;  // O_WRONLY | O_CREAT | O_TRUNC

u32 length_of(const char* text) {
    u32 length = 0;
    while (text[length] != 0) {
        length += 1;
    }
    return length;
}

bool starts_with(const char* text, const char* prefix) {
    u32 i = 0;
    while (prefix[i] != 0) {
        if (text[i] != prefix[i]) {
            return false;
        }
        i += 1;
    }
    return true;
}

bool ends_with(const char* text, const char* suffix) {
    u32 text_length = length_of(text);
    u32 suffix_length = length_of(suffix);
    if (suffix_length > text_length) {
        return false;
    }
    bool matches = starts_with(text + (text_length - suffix_length), suffix);
    return matches;
}

bool write_file(const char* path, const char* content) {
    int descriptor = open(path, open_write_create, 0644u);
    if (descriptor < 0) {
        return false;
    }
    long length = static_cast<long>(length_of(content));
    long written = write(descriptor, content, static_cast<unsigned long>(length));
    close(descriptor);
    return written == length;
}

bool is_word(const char* text, const char* word) {
    bool matches = starts_with(text, word) && length_of(text) == length_of(word);
    return matches;
}

int main(int count, char** arguments) {
    int in = 1;
    while (in < count && !is_word(arguments[in], "--in")) {
        in += 1;
    }
    int out = in + 1;
    while (out < count && !is_word(arguments[out], "--out")) {
        out += 1;
    }
    if (out >= count || out == in + 1) {
        return 3;
    }
    char mode[16] = {};
    int descriptor = open(arguments[in + 1], open_read_only);
    if (descriptor < 0) {
        return 4;
    }
    long got = read(descriptor, mode, 15);
    close(descriptor);
    if (got < 0) {
        return 4;
    }
    if (starts_with(mode, "fail")) {
        return 1;
    }
    bool missing = starts_with(mode, "missing");
    bool extra = starts_with(mode, "extra");
    for (int i = out + 1; i < count; i += 1) {
        if (missing && i == count - 1) {
            continue;
        }
        const char* content = "#include \"mir/core/table.hpp\"\n\nint core_table() {\n    return 7;\n}\n";
        if (ends_with(arguments[i], ".hpp")) {
            content = "int core_table();\n";
        }
        if (!write_file(arguments[i], content)) {
            return 5;
        }
    }
    if (extra && !write_file("extra.txt", "extra\n")) {
        return 5;
    }
    return 0;
}
