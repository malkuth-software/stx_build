// MIR.Core module 5, `text`. See text.hpp for every contract.

#include "mir/core/text.hpp"

namespace mir::core {

namespace {

// ---- Tables ---------------------------------------------------------------

// One entry per byte value.
struct ByteTable {
    u8 entry[256];
};

// UTF-8 as a deterministic automaton (RFC 3629, section 4). The language
// accepted is UTF8-octets = *( UTF8-char ), where
//
//     UTF8-char = UTF8-1 / UTF8-2 / UTF8-3 / UTF8-4
//     UTF8-1    = %x00-7F
//     UTF8-2    = %xC2-DF UTF8-tail
//     UTF8-3    = %xE0 %xA0-BF UTF8-tail / %xE1-EC 2( UTF8-tail ) /
//                 %xED %x80-9F UTF8-tail / %xEE-EF 2( UTF8-tail )
//     UTF8-4    = %xF0 %x90-BF 2( UTF8-tail ) / %xF1-F3 3( UTF8-tail ) /
//                 %xF4 %x80-8F 2( UTF8-tail )
//     UTF8-tail = %x80-BF
//
// The byte classes are the coarsest partition of 0..255 under which every
// range in the grammar is a union of classes: the tail range splits at 8F/90
// and 9F/A0 because the second bytes after E0, ED, F0 and F4 are bounded
// there. E0 excludes the overlong three-byte forms (below U+0800), ED the
// surrogates U+D800..U+DFFF, F0 the overlong four-byte forms (below
// U+10000), F4 everything above U+10FFFF; C0, C1 (overlong two-byte forms)
// and F5..FF (above U+10FFFF, or not a lead) are never accepted.
constexpr u8 class_ascii = 0;     // 00..7F
constexpr u8 class_tail_low = 1;  // 80..8F
constexpr u8 class_tail_mid = 2;  // 90..9F
constexpr u8 class_tail_high = 3; // A0..BF
constexpr u8 class_never = 4;     // C0, C1, F5..FF
constexpr u8 class_lead2 = 5;     // C2..DF
constexpr u8 class_e0 = 6;        // E0
constexpr u8 class_lead3 = 7;     // E1..EC, EE, EF
constexpr u8 class_ed = 8;        // ED
constexpr u8 class_f0 = 9;        // F0
constexpr u8 class_lead4 = 10;    // F1..F3
constexpr u8 class_f4 = 11;       // F4
constexpr u32 utf8_class_count = 12;

constexpr ByteTable make_utf8_classes() {
    ByteTable table = {};
    for (u32 b = 0; b < 256; b += 1) {
        u8 kind = class_never;
        if (b <= 0x7F) {
            kind = class_ascii;
        } else if (b <= 0x8F) {
            kind = class_tail_low;
        } else if (b <= 0x9F) {
            kind = class_tail_mid;
        } else if (b <= 0xBF) {
            kind = class_tail_high;
        } else if (b <= 0xC1) {
            kind = class_never;
        } else if (b <= 0xDF) {
            kind = class_lead2;
        } else if (b == 0xE0) {
            kind = class_e0;
        } else if (b == 0xED) {
            kind = class_ed;
        } else if (b <= 0xEF) {
            kind = class_lead3;
        } else if (b == 0xF0) {
            kind = class_f0;
        } else if (b <= 0xF3) {
            kind = class_lead4;
        } else if (b == 0xF4) {
            kind = class_f4;
        }
        table.entry[b] = kind;
    }
    return table;
}

constexpr ByteTable utf8_classes = make_utf8_classes();

static_assert(utf8_classes.entry[0x7F] == class_ascii && utf8_classes.entry[0x80] == class_tail_low, "class table");
static_assert(utf8_classes.entry[0xC1] == class_never && utf8_classes.entry[0xC2] == class_lead2, "class table");
static_assert(utf8_classes.entry[0xEC] == class_lead3 && utf8_classes.entry[0xEE] == class_lead3, "class table");
static_assert(utf8_classes.entry[0xF4] == class_f4 && utf8_classes.entry[0xF5] == class_never, "class table");
static_assert(utf8_classes.entry[0xFF] == class_never, "class table");

// States, each stored premultiplied by the class count so that a transition
// is one load at state + class. `accept` is the only accepting state and the
// start state; `reject` is a sink; every other state is the remainder of one
// UTF8-char still to be read. All states above `reject` are pending.
constexpr u8 state_accept = 0 * utf8_class_count;
constexpr u8 state_reject = 1 * utf8_class_count;
constexpr u8 state_need1 = 2 * utf8_class_count;     // UTF8-tail
constexpr u8 state_need2 = 3 * utf8_class_count;     // 2( UTF8-tail )
constexpr u8 state_need3 = 4 * utf8_class_count;     // 3( UTF8-tail )
constexpr u8 state_after_e0 = 5 * utf8_class_count;  // %xA0-BF UTF8-tail
constexpr u8 state_after_ed = 6 * utf8_class_count;  // %x80-9F UTF8-tail
constexpr u8 state_after_f0 = 7 * utf8_class_count;  // %x90-BF 2( UTF8-tail )
constexpr u8 state_after_f4 = 8 * utf8_class_count;  // %x80-8F 2( UTF8-tail )
constexpr u32 utf8_state_count = 9;

// Rows by state, columns by class in the order ascii, tail_low, tail_mid,
// tail_high, never, lead2, e0, lead3, ed, f0, lead4, f4.
constexpr u8 utf8_transitions[utf8_state_count * utf8_class_count] = {
    // accept
    state_accept, state_reject, state_reject, state_reject, state_reject, state_need1,
    state_after_e0, state_need2, state_after_ed, state_after_f0, state_need3, state_after_f4,
    // reject
    state_reject, state_reject, state_reject, state_reject, state_reject, state_reject,
    state_reject, state_reject, state_reject, state_reject, state_reject, state_reject,
    // need1
    state_reject, state_accept, state_accept, state_accept, state_reject, state_reject,
    state_reject, state_reject, state_reject, state_reject, state_reject, state_reject,
    // need2
    state_reject, state_need1, state_need1, state_need1, state_reject, state_reject,
    state_reject, state_reject, state_reject, state_reject, state_reject, state_reject,
    // need3
    state_reject, state_need2, state_need2, state_need2, state_reject, state_reject,
    state_reject, state_reject, state_reject, state_reject, state_reject, state_reject,
    // after_e0: A0..BF
    state_reject, state_reject, state_reject, state_need1, state_reject, state_reject,
    state_reject, state_reject, state_reject, state_reject, state_reject, state_reject,
    // after_ed: 80..9F
    state_reject, state_need1, state_need1, state_reject, state_reject, state_reject,
    state_reject, state_reject, state_reject, state_reject, state_reject, state_reject,
    // after_f0: 90..BF
    state_reject, state_reject, state_need2, state_need2, state_reject, state_reject,
    state_reject, state_reject, state_reject, state_reject, state_reject, state_reject,
    // after_f4: 80..8F
    state_reject, state_need2, state_reject, state_reject, state_reject, state_reject,
    state_reject, state_reject, state_reject, state_reject, state_reject, state_reject,
};

// The payload bits a lead byte of each class contributes to the scalar
// value; 0 for the classes that cannot begin a UTF8-char.
constexpr u8 utf8_lead_payload[utf8_class_count] = {
    0x7F, 0x00, 0x00, 0x00, 0x00, 0x1F, 0x0F, 0x0F, 0x0F, 0x07, 0x07, 0x07,
};

// Digit values for parsing: 0..9 for '0'..'9', 10..15 for 'a'..'f' and
// 'A'..'F', `no_digit` for every other byte (the apostrophe included), which
// is at least every radix.
constexpr u8 no_digit = 0xFF;

constexpr ByteTable make_digit_values() {
    ByteTable table = {};
    for (u32 b = 0; b < 256; b += 1) {
        u8 value = no_digit;
        if (b >= '0' && b <= '9') {
            value = static_cast<u8>(b - '0');
        } else if (b >= 'a' && b <= 'f') {
            value = static_cast<u8>(10 + (b - 'a'));
        } else if (b >= 'A' && b <= 'F') {
            value = static_cast<u8>(10 + (b - 'A'));
        }
        table.entry[b] = value;
    }
    return table;
}

constexpr ByteTable digit_values = make_digit_values();

static_assert(digit_values.entry['9'] == 9 && digit_values.entry['f'] == 15 && digit_values.entry['F'] == 15, "digit table");
static_assert(digit_values.entry['\''] == no_digit && digit_values.entry['g'] == no_digit, "digit table");

// The syntax of a parsed number as an automaton over three classes: a digit
// of the radix, the apostrophe, anything else. It accepts digit
// *( [ "'" ] digit ): a non-empty run of digits with single apostrophes
// between digits. States are premultiplied by the class count.
constexpr u32 parse_class_count = 3; // digit = 0, separator = 1, other = 2
constexpr u8 parse_start = 0 * parse_class_count;
constexpr u8 parse_digit = 1 * parse_class_count; // the accepting state
constexpr u8 parse_separator = 2 * parse_class_count;
constexpr u8 parse_reject = 3 * parse_class_count;
constexpr u32 parse_state_count = 4;

constexpr u8 parse_transitions[parse_state_count * parse_class_count] = {
    parse_digit, parse_reject, parse_reject,    // start
    parse_digit, parse_separator, parse_reject, // digit
    parse_digit, parse_reject, parse_reject,    // separator
    parse_reject, parse_reject, parse_reject,   // reject
};

// The hundred two-digit decimal pairs "00" .. "99", pair n at 2n.
struct PairTable {
    u8 entry[200];
};

constexpr PairTable make_decimal_pairs() {
    PairTable table = {};
    for (u32 n = 0; n < 100; n += 1) {
        table.entry[2 * n] = static_cast<u8>('0' + n / 10);
        table.entry[2 * n + 1] = static_cast<u8>('0' + n % 10);
    }
    return table;
}

constexpr PairTable decimal_pairs = make_decimal_pairs();

constexpr u8 hexadecimal_digits[16] = {
    '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f',
};

// ---- Helpers ----------------------------------------------------------------

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "find_byte reads words as little-endian");

// The eight bytes at `at`, the byte at the lowest address least significant.
// `at` must address eight readable bytes; any alignment.
u64 load_word(const u8* at) {
    u64 word = 0;
    __builtin_memcpy(&word, at, 8);
    return word;
}

constexpr u64 byte_ones = 0x0101010101010101;
constexpr u64 byte_highs = 0x8080808080808080;

// The largest number of decimal digits of a u64 (2^64 - 1 has 20) and of
// hexadecimal digits (16).
constexpr u32 decimal_capacity = 20;
constexpr u32 hexadecimal_capacity = 16;

// Writes the shortest decimal digits of `value` into the end of `digits`,
// two at a time from the right, and returns the index of the first digit;
// digits[start .. 20) are written, the rest untouched.
u32 decimal_digits(u64 value, u8 (&digits)[decimal_capacity]) {
    u32 position = decimal_capacity;
    u64 rest = value;
    while (rest >= 100) {
        u64 pair = rest % 100;
        rest = rest / 100;
        position -= 2;
        digits[position] = decimal_pairs.entry[2 * pair];
        digits[position + 1] = decimal_pairs.entry[2 * pair + 1];
    }
    if (rest >= 10) {
        position -= 2;
        digits[position] = decimal_pairs.entry[2 * rest];
        digits[position + 1] = decimal_pairs.entry[2 * rest + 1];
    } else {
        position -= 1;
        digits[position] = static_cast<u8>('0' + rest);
    }
    return position;
}

// As `decimal_digits`, in lower-case hexadecimal, one nibble at a time.
u32 hexadecimal_digits_of(u64 value, u8 (&digits)[hexadecimal_capacity]) {
    u32 position = hexadecimal_capacity;
    u64 rest = value;
    do {
        position -= 1;
        digits[position] = hexadecimal_digits[rest & 0xF];
        rest = rest >> 4;
    } while (rest != 0);
    return position;
}

// Appends `count` copies of `value` under the writer's truncation rule.
void append_fill(Writer& writer, u8 value, usize count) {
    require(writer.length <= writer.storage.count, MIR_SITE);
    if (writer.truncated) {
        return;
    }
    usize room = writer.storage.count - writer.length;
    usize n = minimum(room, count);
    if (n != 0) {
        MutableBytes destination = {writer.storage.data + writer.length, n};
        fill(destination, value);
        writer.length += n;
    }
    if (n < count) {
        writer.truncated = true;
    }
}

void require_fill(u8 fill_byte) {
    require(fill_byte == '0' || fill_byte == ' ', MIR_SITE);
}

} // namespace

// ---- Ordering, equality, search -------------------------------------------

i32 text_compare(Text a, Text b) {
    i32 order = compare(a, b);
    return order;
}

bool text_equal(Text a, Text b) {
    bool same = equal(a, b);
    return same;
}

bool starts_with(Text text, Text prefix) {
    if (prefix.count > text.count) {
        return false;
    }
    if (prefix.count == 0) {
        return true;
    }
    bool same = __builtin_memcmp(text.data, prefix.data, prefix.count) == 0;
    return same;
}

bool ends_with(Text text, Text suffix) {
    if (suffix.count > text.count) {
        return false;
    }
    if (suffix.count == 0) {
        return true;
    }
    const u8* tail = text.data + (text.count - suffix.count);
    bool same = __builtin_memcmp(tail, suffix.data, suffix.count) == 0;
    return same;
}

// Whole words first. In `difference = word ^ pattern` a matching byte is
// zero; (difference - 0x01..01) & ~difference & 0x80..80 sets the high bit of
// every zero byte and, through the borrow a zero byte propagates upwards,
// possibly of higher bytes, but never of a byte below the lowest zero one.
// The lowest set bit therefore marks exactly the first match. The tail of
// fewer than eight bytes is scanned bytewise.
usize find_byte(Text text, u8 value) {
    const u8* data = text.data;
    usize count = text.count;
    u64 pattern = byte_ones * value;
    usize whole = count - (count % 8);
    usize index = 0;
    while (index < whole) {
        u64 difference = load_word(data + index) ^ pattern;
        u64 zeros = (difference - byte_ones) & ~difference & byte_highs;
        if (zeros != 0) {
            usize offset = trailing_zeros(zeros) / 8;
            return index + offset;
        }
        index += 8;
    }
    while (index < count) {
        if (data[index] == value) {
            return index;
        }
        index += 1;
    }
    return count;
}

usize find(Text text, Text needle) {
    if (needle.count == 0) {
        return 0;
    }
    if (needle.count > text.count) {
        return text.count;
    }
    usize last_start = text.count - needle.count;
    u8 first = needle.data[0];
    usize rest = needle.count - 1;
    usize position = 0;
    while (position <= last_start) {
        Text starts = {text.data + position, last_start + 1 - position};
        usize offset = find_byte(starts, first);
        if (offset == starts.count) {
            return text.count;
        }
        usize candidate = position + offset;
        if (rest == 0) {
            return candidate;
        }
        if (__builtin_memcmp(text.data + candidate + 1, needle.data + 1, rest) == 0) {
            return candidate;
        }
        position = candidate + 1;
    }
    return text.count;
}

// ---- UTF-8 ------------------------------------------------------------------

bool utf8_valid(Text text) {
    const u8* data = text.data;
    usize count = text.count;
    u32 state = state_accept;
    for (usize index = 0; index < count; index += 1) {
        state = utf8_transitions[state + utf8_classes.entry[data[index]]];
    }
    bool accepted = state == state_accept;
    return accepted;
}

// The automaton of utf8_valid, run until it leaves the pending states, with
// the payload bits gathered on the way: the lead contributes the bits its
// class marks, each tail its low six.
Result<Scalar> utf8_decode(Text text) {
    if (text.count == 0) {
        return failure<Scalar>(Status::limit);
    }
    u8 lead = text.data[0];
    u8 lead_class = utf8_classes.entry[lead];
    u32 state = utf8_transitions[state_accept + lead_class];
    u32 value = lead & utf8_lead_payload[lead_class];
    usize length = 1;
    while (state > state_reject && length < text.count) {
        u8 tail = text.data[length];
        state = utf8_transitions[state + utf8_classes.entry[tail]];
        value = (value << 6) | (tail & 0x3Fu);
        length += 1;
    }
    if (state != state_accept) {
        return failure<Scalar>(Status::invalid);
    }
    Scalar scalar = {value, static_cast<u32>(length)};
    return success(scalar);
}

Result<u32> utf8_encode(u32 value, MutableBytes into) {
    bool surrogate = value >= 0xD800 && value <= 0xDFFF;
    if (surrogate || value > 0x10FFFF) {
        return failure<u32>(Status::invalid);
    }
    u32 length = 4;
    if (value < 0x80) {
        length = 1;
    } else if (value < 0x800) {
        length = 2;
    } else if (value < 0x10000) {
        length = 3;
    }
    if (into.count < length) {
        return failure<u32>(Status::limit);
    }
    u8* out = into.data;
    switch (length) {
    case 1:
        out[0] = static_cast<u8>(value);
        break;
    case 2:
        out[0] = static_cast<u8>(0xC0 | (value >> 6));
        out[1] = static_cast<u8>(0x80 | (value & 0x3F));
        break;
    case 3:
        out[0] = static_cast<u8>(0xE0 | (value >> 12));
        out[1] = static_cast<u8>(0x80 | ((value >> 6) & 0x3F));
        out[2] = static_cast<u8>(0x80 | (value & 0x3F));
        break;
    default:
        out[0] = static_cast<u8>(0xF0 | (value >> 18));
        out[1] = static_cast<u8>(0x80 | ((value >> 12) & 0x3F));
        out[2] = static_cast<u8>(0x80 | ((value >> 6) & 0x3F));
        out[3] = static_cast<u8>(0x80 | (value & 0x3F));
        break;
    }
    return success(length);
}

// ---- Integer parsing --------------------------------------------------------

// One pass, no exit: each byte advances the syntax automaton and the
// accumulator. A byte that is not a digit of the radix scales by 1 and adds
// 0, so it leaves the accumulator alone; overflow of either step is OR-ed
// into a sticky flag, after which the accumulator is meaningless but the
// syntax is still checked to the end. Syntax decides `invalid` before the
// flag decides `limit`.
Result<u64> parse_unsigned(Text text, Base base) {
    u64 radix = static_cast<u8>(base);
    require(radix == 2 || radix == 8 || radix == 10 || radix == 16, MIR_SITE);
    u32 state = parse_start;
    u64 value = 0;
    u32 overflowed = 0;
    for (usize index = 0; index < text.count; index += 1) {
        u8 b = text.data[index];
        u64 digit = digit_values.entry[b];
        u32 is_digit = static_cast<u32>(digit < radix);
        u32 is_separator = static_cast<u32>(b == '\'');
        u32 kind = 2 - 2 * is_digit - is_separator; // digit 0, separator 1, other 2
        state = parse_transitions[state + kind];
        u64 scale = 1 + is_digit * (radix - 1);
        u64 addend = is_digit * digit;
        u64 product = 0;
        overflowed |= static_cast<u32>(__builtin_mul_overflow(value, scale, &product));
        u64 sum = 0;
        overflowed |= static_cast<u32>(__builtin_add_overflow(product, addend, &sum));
        value = sum;
    }
    if (state != parse_digit) {
        return failure<u64>(Status::invalid);
    }
    if (overflowed != 0) {
        return failure<u64>(Status::limit);
    }
    return success(value);
}

Result<i64> parse_signed(Text text, Base base) {
    bool negative = false;
    Text magnitude_text = text;
    if (text.count != 0 && (text.data[0] == '-' || text.data[0] == '+')) {
        negative = text.data[0] == '-';
        magnitude_text = Text{text.data + 1, text.count - 1};
    }
    Result<u64> magnitude = parse_unsigned(magnitude_text, base);
    if (magnitude.status != Status::ok) {
        return failure<i64>(magnitude.status);
    }
    u64 bound = (u64{1} << 63) - 1;
    if (negative) {
        bound = u64{1} << 63;
    }
    if (magnitude.value > bound) {
        return failure<i64>(Status::limit);
    }
    u64 bits = magnitude.value;
    if (negative) {
        bits = u64{0} - magnitude.value;
    }
    // In range by the bound above; the conversion is the two's-complement
    // reinterpretation C++20 defines, so 2^63 negated becomes -2^63.
    i64 result = static_cast<i64>(bits);
    return success(result);
}

// ---- Formatting -------------------------------------------------------------

void Writer::bytes(Text text) {
    require(length <= storage.count, MIR_SITE);
    if (truncated) {
        return;
    }
    usize room = storage.count - length;
    usize n = minimum(room, text.count);
    if (n != 0) {
        MutableBytes destination = {storage.data + length, n};
        Bytes source = {text.data, n};
        move_bytes(destination, source);
        length += n;
    }
    if (n < text.count) {
        truncated = true;
    }
}

void Writer::byte(u8 value) {
    Text one = {&value, 1};
    bytes(one);
}

void Writer::unsigned_decimal(u64 value) {
    u8 digits[decimal_capacity];
    u32 start = decimal_digits(value, digits);
    Text text = {digits + start, decimal_capacity - start};
    bytes(text);
}

// A sign that does not fit truncates, and the digits then write nothing, so
// the two appends produce the same prefix as one.
void Writer::signed_decimal(i64 value) {
    u64 magnitude = static_cast<u64>(value);
    if (value < 0) {
        byte(static_cast<u8>('-'));
        magnitude = u64{0} - magnitude;
    }
    unsigned_decimal(magnitude);
}

void Writer::hexadecimal(u64 value, u32 width, u8 fill) {
    require_fill(fill);
    u8 digits[hexadecimal_capacity];
    u32 start = hexadecimal_digits_of(value, digits);
    u32 count = hexadecimal_capacity - start;
    if (width > count) {
        append_fill(*this, fill, width - count);
    }
    Text text = {digits + start, count};
    bytes(text);
}

void Writer::decimal_padded(u64 value, u32 width, u8 fill) {
    require_fill(fill);
    u8 digits[decimal_capacity];
    u32 start = decimal_digits(value, digits);
    u32 count = decimal_capacity - start;
    if (width > count) {
        append_fill(*this, fill, width - count);
    }
    Text text = {digits + start, count};
    bytes(text);
}

Text Writer::written() const {
    Text text = {storage.data, length};
    return text;
}

Writer writer_over(MutableBytes storage) {
    Writer writer = {storage, 0, false};
    return writer;
}

} // namespace mir::core
