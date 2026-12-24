// Tests of MIR.Core module 5, `text`. Every expected value is a published
// vector (its source named), a count derived from the grammar of RFC 3629,
// or the output of an independent reference written here in the plainest
// form of the rule it checks.

#include "mir/core/text.hpp"
#include "mir/core/test.hpp"

namespace mir::core {

namespace {

// ---- Test-local storage and generation --------------------------------------

// A bounded byte string assembled by one test; owned by that test's frame.
constexpr usize buffer_capacity = 128;

struct Buffer {
    u8 bytes[buffer_capacity];
    usize count;
};

Buffer empty_buffer() {
    Buffer buffer = {};
    return buffer;
}

void push(Buffer& buffer, u8 value) {
    require(buffer.count < buffer_capacity, MIR_SITE);
    buffer.bytes[buffer.count] = value;
    buffer.count += 1;
}

void push_repeated(Buffer& buffer, u8 value, usize count) {
    for (usize i = 0; i < count; i += 1) {
        push(buffer, value);
    }
}

void push_text(Buffer& buffer, Text text) {
    for (usize i = 0; i < text.count; i += 1) {
        push(buffer, text[i]);
    }
}

// Inserts `value` before the first byte.
void push_front(Buffer& buffer, u8 value) {
    require(buffer.count < buffer_capacity, MIR_SITE);
    usize i = buffer.count;
    while (i > 0) {
        buffer.bytes[i] = buffer.bytes[i - 1];
        i -= 1;
    }
    buffer.bytes[0] = value;
    buffer.count += 1;
}

// A borrow of the buffer's live bytes, valid while the buffer is unchanged.
Text view(const Buffer& buffer) {
    Text text = {buffer.bytes, buffer.count};
    return text;
}
Text view(const Buffer&& buffer) = delete;

// The bytes of a terminated string with static storage, without the terminator.
Text text_of(const char* string) {
    usize count = 0;
    while (string[count] != 0) {
        count += 1;
    }
    Text text = {reinterpret_cast<const u8*>(string), count};
    return text;
}

// Knuth's MMIX linear congruential generator; fixed seed per test.
struct Generator {
    u64 state;
};

u64 next_value(Generator& generator) {
    generator.state = generator.state * u64{6364136223846793005} + u64{1442695040888963407};
    return generator.state;
}

constexpr u64 u64_max = 0xFFFFFFFFFFFFFFFF;
constexpr i64 i64_max = 9223372036854775807;
constexpr i64 i64_min = -9223372036854775807 - 1;

// ---- References for ordering and search -------------------------------------

i32 reference_compare(Text a, Text b) {
    usize shorter = a.count;
    if (b.count < shorter) {
        shorter = b.count;
    }
    for (usize i = 0; i < shorter; i += 1) {
        if (a[i] != b[i]) {
            if (a[i] < b[i]) {
                return -1;
            }
            return 1;
        }
    }
    if (a.count == b.count) {
        return 0;
    }
    if (a.count < b.count) {
        return -1;
    }
    return 1;
}

bool reference_starts_with(Text text, Text prefix) {
    if (prefix.count > text.count) {
        return false;
    }
    for (usize i = 0; i < prefix.count; i += 1) {
        if (text[i] != prefix[i]) {
            return false;
        }
    }
    return true;
}

bool reference_ends_with(Text text, Text suffix) {
    if (suffix.count > text.count) {
        return false;
    }
    usize offset = text.count - suffix.count;
    for (usize i = 0; i < suffix.count; i += 1) {
        if (text[offset + i] != suffix[i]) {
            return false;
        }
    }
    return true;
}

// Every start position in order, every byte compared.
usize reference_find(Text text, Text needle) {
    if (needle.count == 0) {
        return 0;
    }
    if (needle.count > text.count) {
        return text.count;
    }
    for (usize start = 0; start + needle.count <= text.count; start += 1) {
        usize matched = 0;
        while (matched < needle.count && text[start + matched] == needle[matched]) {
            matched += 1;
        }
        if (matched == needle.count) {
            return start;
        }
    }
    return text.count;
}

// The strings of length 0..3 over four bytes that straddle the signed and
// unsigned boundaries: 1 + 4 + 16 + 64 = 85, enumerated by length, then by
// code in base 4.
constexpr u8 generated_alphabet[4] = {0x00, 0x7F, 0x80, 0xFF};
constexpr u32 generated_count = 85;

Text generated_string(u32 ordinal, u8 (&storage)[3]) {
    u32 rest = ordinal;
    u32 length = 0;
    u32 block = 1;
    while (rest >= block) {
        rest -= block;
        length += 1;
        block *= 4;
    }
    for (u32 i = 0; i < length; i += 1) {
        storage[length - 1 - i] = generated_alphabet[rest % 4];
        rest /= 4;
    }
    Text text = {storage, length};
    return text;
}
Text generated_string(u32 ordinal, u8 (&&storage)[3]) = delete;

void test_ordering_and_equality(Test& test) {
    u32 disagreements = 0;
    for (u32 i = 0; i < generated_count; i += 1) {
        u8 a_storage[3] = {};
        Text a = generated_string(i, a_storage);
        for (u32 j = 0; j < generated_count; j += 1) {
            u8 b_storage[3] = {};
            Text b = generated_string(j, b_storage);
            i32 expected = reference_compare(a, b);
            i32 order = text_compare(a, b);
            i32 reverse = text_compare(b, a);
            bool agrees = order == expected && order == compare(a, b) && reverse == -expected;
            bool same = text_equal(a, b);
            agrees = agrees && same == (expected == 0) && same == equal(a, b);
            agrees = agrees && same == (i == j);
            if (!agrees) {
                disagreements += 1;
            }
        }
    }
    MIR_CHECK(test, disagreements == 0);
}

void test_prefix_suffix_and_find_over_pairs(Test& test) {
    u32 disagreements = 0;
    for (u32 i = 0; i < generated_count; i += 1) {
        u8 a_storage[3] = {};
        Text a = generated_string(i, a_storage);
        for (u32 j = 0; j < generated_count; j += 1) {
            u8 b_storage[3] = {};
            Text b = generated_string(j, b_storage);
            bool agrees = starts_with(a, b) == reference_starts_with(a, b);
            agrees = agrees && ends_with(a, b) == reference_ends_with(a, b);
            agrees = agrees && find(a, b) == reference_find(a, b);
            if (!agrees) {
                disagreements += 1;
            }
        }
    }
    MIR_CHECK(test, disagreements == 0);
}

// The needle "a..ab" of length m placed at p in a text of 'a': no earlier
// start can match, because it would need its 'b' at an index < p + m - 1,
// where the text holds 'a'. Covers every position, the last possible one
// included.
void test_find_every_position(Test& test) {
    u32 disagreements = 0;
    u8 storage[48] = {};
    for (usize length = 1; length <= 40; length += 1) {
        for (usize needle_length = 1; needle_length <= length; needle_length += 1) {
            for (usize position = 0; position + needle_length <= length; position += 1) {
                for (usize i = 0; i < length; i += 1) {
                    storage[i] = 'a';
                }
                storage[position + needle_length - 1] = 'b';
                Text text = {storage, length};
                Buffer needle = empty_buffer();
                push_repeated(needle, 'a', needle_length - 1);
                push(needle, 'b');
                if (find(text, view(needle)) != position) {
                    disagreements += 1;
                }
                // The same needle borrowed from the text itself.
                Text inside = {storage + position, needle_length};
                if (find(text, inside) != position) {
                    disagreements += 1;
                }
            }
        }
    }
    MIR_CHECK(test, disagreements == 0);
}

void test_find_absent_longer_and_empty(Test& test) {
    u8 storage[24] = {};
    for (usize i = 0; i < 24; i += 1) {
        storage[i] = 'a';
    }
    Text nothing = {nullptr, 0};
    MIR_CHECK(test, find(nothing, nothing) == 0);
    MIR_CHECK(test, find_byte(nothing, 'a') == 0);
    for (usize length = 0; length <= 20; length += 1) {
        Text text = {storage, length};
        MIR_CHECK(test, find(text, nothing) == 0);
        Text empty_here = {storage + length, 0};
        MIR_CHECK(test, find(text, empty_here) == 0);
        // Longer by one and by two, the text being the needle's prefix.
        Text longer = {storage, length + 1};
        Text longer_two = {storage, length + 2};
        MIR_CHECK(test, find(text, longer) == length);
        MIR_CHECK(test, find(text, longer_two) == length);
        // Absent: the first byte occurs everywhere, the last nowhere.
        for (usize needle_length = 1; needle_length <= length; needle_length += 1) {
            Buffer needle = empty_buffer();
            push_repeated(needle, 'a', needle_length - 1);
            push(needle, 'c');
            MIR_CHECK(test, find(text, view(needle)) == length);
        }
        MIR_CHECK(test, find_byte(text, 'c') == length);
    }
}

// Every data alignment 0..7 and every length 0..56, which crosses the word
// boundaries of find_byte. Every other byte is one bit away from the value,
// so for the value 00 the bytes above a match are 01, the pattern for which
// the borrow marks false positives above the first zero; the value also
// stands just past the end of the text.
void test_find_byte_alignments(Test& test) {
    constexpr u8 values[5] = {0x00, 0x01, 0x7F, 0x80, 0xFF};
    u32 disagreements = 0;
    u8 storage[80] = {};
    for (u32 v = 0; v < 5; v += 1) {
        u8 value = values[v];
        u8 other = static_cast<u8>(value ^ 0x01);
        for (usize offset = 0; offset < 8; offset += 1) {
            for (usize length = 0; length <= 56; length += 1) {
                Text text = {storage + offset, length};
                for (usize i = 0; i < 80; i += 1) {
                    storage[i] = other;
                }
                storage[offset + length] = value;
                if (find_byte(text, value) != length) {
                    disagreements += 1;
                }
                for (usize position = 0; position < length; position += 1) {
                    // Layout 0: the value at the match and everywhere after.
                    for (usize i = 0; i < 80; i += 1) {
                        storage[i] = other;
                    }
                    for (usize i = position; i <= length; i += 1) {
                        storage[offset + i] = value;
                    }
                    if (find_byte(text, value) != position) {
                        disagreements += 1;
                    }
                    // Layout 1: the value at the match only, its neighbours
                    // one bit away on both sides, and just past the end.
                    for (usize i = position + 1; i < length; i += 1) {
                        storage[offset + i] = other;
                    }
                    if (find_byte(text, value) != position) {
                        disagreements += 1;
                    }
                }
            }
        }
    }
    MIR_CHECK(test, disagreements == 0);
}

// Texts over {a, b} and needles drawn from them or generated, so that the
// first byte recurs and partial matches abound.
void test_find_generated(Test& test) {
    Generator generator = {0x7E57'0005'0000'0001};
    u32 disagreements = 0;
    for (u32 round = 0; round < 4000; round += 1) {
        Buffer text = empty_buffer();
        usize text_length = next_value(generator) >> 58; // 0..63
        for (usize i = 0; i < text_length; i += 1) {
            push(text, static_cast<u8>('a' + ((next_value(generator) >> 63) & 1)));
        }
        Buffer needle = empty_buffer();
        usize needle_length = 1 + (next_value(generator) >> 61); // 1..8
        for (usize i = 0; i < needle_length; i += 1) {
            push(needle, static_cast<u8>('a' + ((next_value(generator) >> 63) & 1)));
        }
        if (find(view(text), view(needle)) != reference_find(view(text), view(needle))) {
            disagreements += 1;
        }
    }
    MIR_CHECK(test, disagreements == 0);
}

// ---- UTF-8 reference ----------------------------------------------------------

struct ReferenceScalar {
    Status status;
    u32 value;
    u32 length;
};

// The plain rule of RFC 3629 on the prefix of `text`: the lead byte's high
// bits give the length (0xxxxxxx, 110xxxxx, 1110xxxx, 11110xxx), every
// following byte must be 10xxxxxx, the value is assembled by shifts, and it
// must be the shortest form (at least 0x80, 0x800, 0x10000 for lengths 2, 3,
// 4), outside U+D800..U+DFFF, and at most U+10FFFF.
ReferenceScalar reference_decode(Text text) {
    ReferenceScalar refused = {Status::invalid, 0, 0};
    if (text.count == 0) {
        ReferenceScalar empty = {Status::limit, 0, 0};
        return empty;
    }
    u32 lead = text[0];
    u32 length = 0;
    u32 value = 0;
    u32 smallest = 0;
    if (lead < 0x80) {
        length = 1;
        value = lead;
        smallest = 0;
    } else if ((lead & 0xE0) == 0xC0) {
        length = 2;
        value = lead & 0x1F;
        smallest = 0x80;
    } else if ((lead & 0xF0) == 0xE0) {
        length = 3;
        value = lead & 0x0F;
        smallest = 0x800;
    } else if ((lead & 0xF8) == 0xF0) {
        length = 4;
        value = lead & 0x07;
        smallest = 0x10000;
    } else {
        return refused;
    }
    if (text.count < length) {
        return refused;
    }
    for (u32 i = 1; i < length; i += 1) {
        u32 b = text[i];
        if ((b & 0xC0) != 0x80) {
            return refused;
        }
        value = (value << 6) | (b & 0x3F);
    }
    if (value < smallest) {
        return refused;
    }
    if (value >= 0xD800 && value <= 0xDFFF) {
        return refused;
    }
    if (value > 0x10FFFF) {
        return refused;
    }
    ReferenceScalar decoded = {Status::ok, value, length};
    return decoded;
}

bool reference_valid(Text text) {
    usize position = 0;
    while (position < text.count) {
        Text rest = {text.data + position, text.count - position};
        ReferenceScalar scalar = reference_decode(rest);
        if (scalar.status != Status::ok) {
            return false;
        }
        position += scalar.length;
    }
    return true;
}

// The encoded length by the table of RFC 3629, section 3.
u32 reference_length(u32 value) {
    if (value <= 0x7F) {
        return 1;
    }
    if (value <= 0x7FF) {
        return 2;
    }
    if (value <= 0xFFFF) {
        return 3;
    }
    return 4;
}

bool utf8_agrees(Text text) {
    bool valid = utf8_valid(text) == reference_valid(text);
    Result<Scalar> decoded = utf8_decode(text);
    ReferenceScalar expected = reference_decode(text);
    bool same = decoded.status == expected.status && decoded.value.value == expected.value && decoded.value.length == expected.length;
    return valid && same;
}

// Valid one-byte texts: 00..7F, 128. Valid two-byte texts: two UTF8-1
// (128 * 128) or one UTF8-2 (C2..DF, 30 leads, times 64 tails): 18304.
void test_utf8_one_and_two_bytes(Test& test) {
    u8 sequence[2] = {};
    u32 disagreements = 0;
    u32 valid_one = 0;
    u32 valid_two = 0;
    for (u32 b0 = 0; b0 < 256; b0 += 1) {
        sequence[0] = static_cast<u8>(b0);
        Text one = {sequence, 1};
        if (!utf8_agrees(one)) {
            disagreements += 1;
        }
        if (utf8_valid(one)) {
            valid_one += 1;
        }
        for (u32 b1 = 0; b1 < 256; b1 += 1) {
            sequence[1] = static_cast<u8>(b1);
            Text two = {sequence, 2};
            if (!utf8_agrees(two)) {
                disagreements += 1;
            }
            if (utf8_valid(two)) {
                valid_two += 1;
            }
        }
    }
    MIR_CHECK(test, disagreements == 0);
    MIR_CHECK(test, valid_one == 128);
    MIR_CHECK(test, valid_two == 128 * 128 + 30 * 64);
}

void check_three_byte_lead(Test& test, u8 lead, u32 expected_valid) {
    u8 sequence[3] = {lead, 0, 0};
    u32 disagreements = 0;
    u32 valid = 0;
    for (u32 x = 0; x < 256; x += 1) {
        sequence[1] = static_cast<u8>(x);
        for (u32 y = 0; y < 256; y += 1) {
            sequence[2] = static_cast<u8>(y);
            Text text = {sequence, 3};
            if (!utf8_agrees(text)) {
                disagreements += 1;
            }
            if (utf8_valid(text)) {
                valid += 1;
            }
        }
    }
    MIR_CHECK(test, disagreements == 0);
    MIR_CHECK(test, valid == expected_valid);
}

void check_four_byte_lead(Test& test, u8 lead, u32 expected_valid) {
    u8 sequence[4] = {lead, 0, 0, 0};
    u32 disagreements = 0;
    u32 valid = 0;
    for (u32 x = 0; x < 256; x += 1) {
        sequence[1] = static_cast<u8>(x);
        for (u32 y = 0; y < 256; y += 1) {
            sequence[2] = static_cast<u8>(y);
            for (u32 z = 0; z < 256; z += 1) {
                sequence[3] = static_cast<u8>(z);
                Text text = {sequence, 4};
                if (!utf8_agrees(text)) {
                    disagreements += 1;
                }
                if (utf8_valid(text)) {
                    valid += 1;
                }
            }
        }
    }
    MIR_CHECK(test, disagreements == 0);
    MIR_CHECK(test, valid == expected_valid);
}

// Three-byte texts with a boundary lead. E0: A0..BF then a tail, 32 * 64.
// ED: 80..9F then a tail, 32 * 64. EF: any two tails, 64 * 64. F0, F4: a
// four-byte lead cut short, none. F5: never a lead, none.
void test_utf8_three_byte_boundaries(Test& test) {
    check_three_byte_lead(test, 0xE0, 32 * 64);
    check_three_byte_lead(test, 0xED, 32 * 64);
    check_three_byte_lead(test, 0xEF, 64 * 64);
    check_three_byte_lead(test, 0xF0, 0);
    check_three_byte_lead(test, 0xF4, 0);
    check_three_byte_lead(test, 0xF5, 0);
}

// Four-byte texts with a boundary lead. A three-byte lead is valid exactly
// when its three-byte prefix is and the fourth byte is UTF8-1 (128 values).
// F0: 90..BF then two tails, 48 * 64 * 64. F4: 80..8F then two tails,
// 16 * 64 * 64. F5: none.
void test_utf8_four_byte_e0(Test& test) {
    check_four_byte_lead(test, 0xE0, 32 * 64 * 128);
}

void test_utf8_four_byte_ed(Test& test) {
    check_four_byte_lead(test, 0xED, 32 * 64 * 128);
}

void test_utf8_four_byte_ef(Test& test) {
    check_four_byte_lead(test, 0xEF, 64 * 64 * 128);
}

void test_utf8_four_byte_f0(Test& test) {
    check_four_byte_lead(test, 0xF0, 48 * 64 * 64);
}

void test_utf8_four_byte_f4(Test& test) {
    check_four_byte_lead(test, 0xF4, 16 * 64 * 64);
}

void test_utf8_four_byte_f5(Test& test) {
    check_four_byte_lead(test, 0xF5, 0);
}

constexpr u8 sentinel = 0xA5;

// Every scalar value: encode into room to spare, check the length against
// RFC 3629's table, the bytes after it untouched, the reference decoding of
// the result, utf8_decode and utf8_valid; then every storage too short by at
// least one byte is `limit` and untouched.
void test_utf8_round_trip(Test& test) {
    u32 disagreements = 0;
    for (u32 value = 0; value <= 0x10FFFF; value += 1) {
        if (value >= 0xD800 && value <= 0xDFFF) {
            continue;
        }
        u8 out[6] = {sentinel, sentinel, sentinel, sentinel, sentinel, sentinel};
        MutableBytes into = {out, 6};
        Result<u32> encoded = utf8_encode(value, into);
        u32 length = reference_length(value);
        bool agrees = encoded.status == Status::ok && encoded.value == length;
        for (u32 i = length; i < 6; i += 1) {
            agrees = agrees && out[i] == sentinel;
        }
        Text text = {out, length};
        ReferenceScalar reference = reference_decode(text);
        agrees = agrees && reference.status == Status::ok && reference.value == value && reference.length == length;
        Result<Scalar> decoded = utf8_decode(text);
        agrees = agrees && decoded.status == Status::ok && decoded.value.value == value && decoded.value.length == length;
        agrees = agrees && utf8_valid(text);
        for (u32 size = 0; size < length; size += 1) {
            u8 small[4] = {sentinel, sentinel, sentinel, sentinel};
            MutableBytes short_into = {small, size};
            Result<u32> refused = utf8_encode(value, short_into);
            agrees = agrees && refused.status == Status::limit && refused.value == 0;
            agrees = agrees && small[0] == sentinel && small[1] == sentinel && small[2] == sentinel && small[3] == sentinel;
        }
        if (!agrees) {
            disagreements += 1;
        }
    }
    MIR_CHECK(test, disagreements == 0);
}

void check_encode_refused(Test& test, u32 value) {
    u8 out[4] = {sentinel, sentinel, sentinel, sentinel};
    MutableBytes into = {out, 4};
    Result<u32> refused = utf8_encode(value, into);
    MutableBytes none = {out, 0};
    Result<u32> refused_empty = utf8_encode(value, none);
    bool agrees = refused.status == Status::invalid && refused.value == 0;
    agrees = agrees && refused_empty.status == Status::invalid;
    agrees = agrees && out[0] == sentinel && out[1] == sentinel && out[2] == sentinel && out[3] == sentinel;
    MIR_CHECK(test, agrees);
}

void test_utf8_encode_refuses(Test& test) {
    for (u32 value = 0xD800; value <= 0xDFFF; value += 1) {
        check_encode_refused(test, value);
    }
    check_encode_refused(test, 0x110000);
    check_encode_refused(test, 0x110001);
    check_encode_refused(test, 0x1FFFFF);
    check_encode_refused(test, 0x7FFFFFFF);
    check_encode_refused(test, 0x80000000);
    check_encode_refused(test, 0xFFFFFFFF);
    // A representable value into no room is `limit`.
    u8 out[1] = {sentinel};
    MutableBytes none = {out, 0};
    Result<u32> refused = utf8_encode(0, none);
    MIR_CHECK(test, refused.status == Status::limit && out[0] == sentinel);
}

void test_utf8_empty(Test& test) {
    Text nothing = {nullptr, 0};
    Result<Scalar> decoded = utf8_decode(nothing);
    MIR_CHECK(test, decoded.status == Status::limit);
    MIR_CHECK(test, decoded.value.value == 0 && decoded.value.length == 0);
    MIR_CHECK(test, utf8_valid(nothing));
}

// The examples of RFC 3629, section 7, copied byte for byte with the scalar
// values the RFC names for them.
struct Utf8Vector {
    u8 bytes[12];
    u32 byte_count;
    u32 scalars[4];
    u32 scalar_count;
};

constexpr Utf8Vector rfc3629_vectors[] = {
    // "A<NOT IDENTICAL TO><ALPHA>."
    {{0x41, 0xE2, 0x89, 0xA2, 0xCE, 0x91, 0x2E}, 7, {0x0041, 0x2262, 0x0391, 0x002E}, 4},
    // The Korean word "hangugeo"
    {{0xED, 0x95, 0x9C, 0xEA, 0xB5, 0xAD, 0xEC, 0x96, 0xB4}, 9, {0xD55C, 0xAD6D, 0xC5B4}, 3},
    // The Japanese word "nihongo"
    {{0xE6, 0x97, 0xA5, 0xE6, 0x9C, 0xAC, 0xE8, 0xAA, 0x9E}, 9, {0x65E5, 0x672C, 0x8A9E}, 3},
    // U+233B4 preceded by a byte order mark
    {{0xEF, 0xBB, 0xBF, 0xF0, 0xA3, 0x8E, 0xB4}, 7, {0xFEFF, 0x233B4}, 2},
};

void test_utf8_published_vectors(Test& test) {
    for (u32 v = 0; v < sizeof(rfc3629_vectors) / sizeof(rfc3629_vectors[0]); v += 1) {
        const Utf8Vector& vector = rfc3629_vectors[v];
        Text text = {vector.bytes, vector.byte_count};
        MIR_CHECK(test, utf8_valid(text));
        usize position = 0;
        Buffer encoded = empty_buffer();
        for (u32 s = 0; s < vector.scalar_count; s += 1) {
            Text rest = {text.data + position, text.count - position};
            Result<Scalar> decoded = utf8_decode(rest);
            MIR_CHECK(test, decoded.status == Status::ok && decoded.value.value == vector.scalars[s]);
            position += decoded.value.length;
            u8 out[4] = {};
            MutableBytes into = {out, 4};
            Result<u32> length = utf8_encode(vector.scalars[s], into);
            MIR_CHECK(test, length.status == Status::ok);
            Text piece = {out, length.value};
            push_text(encoded, piece);
        }
        MIR_CHECK(test, position == text.count);
        MIR_CHECK(test, text_equal(view(encoded), text));
    }
}

// A run of scalars at every length boundary: the whole is valid, and a
// prefix is valid exactly when it ends at a scalar boundary.
void test_utf8_concatenation(Test& test) {
    constexpr u32 scalars[] = {0x0, 0x7F, 0x80, 0x7FF, 0x800, 0xD7FF, 0xE000, 0xFFFD, 0xFFFF, 0x10000, 0x10FFFF, 0x41};
    Buffer text = empty_buffer();
    bool boundary[buffer_capacity + 1] = {};
    boundary[0] = true;
    for (u32 s = 0; s < sizeof(scalars) / sizeof(scalars[0]); s += 1) {
        u8 out[4] = {};
        MutableBytes into = {out, 4};
        Result<u32> length = utf8_encode(scalars[s], into);
        MIR_CHECK(test, length.status == Status::ok);
        Text piece = {out, length.value};
        push_text(text, piece);
        boundary[text.count] = true;
    }
    MIR_CHECK(test, utf8_valid(view(text)));
    for (usize cut = 0; cut <= text.count; cut += 1) {
        Text prefix = {text.bytes, cut};
        MIR_CHECK(test, utf8_valid(prefix) == boundary[cut]);
        MIR_CHECK(test, utf8_valid(prefix) == reference_valid(prefix));
    }
}

// ---- Writer reference ---------------------------------------------------------

constexpr u8 reference_hex_digits[16] = {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

// Decimal digits one at a time by division by ten.
void reference_decimal(Buffer& buffer, u64 value) {
    u8 reversed[20] = {};
    u32 count = 0;
    u64 rest = value;
    do {
        reversed[count] = static_cast<u8>('0' + rest % 10);
        rest = rest / 10;
        count += 1;
    } while (rest != 0);
    while (count > 0) {
        count -= 1;
        push(buffer, reversed[count]);
    }
}

void reference_signed_decimal(Buffer& buffer, i64 value) {
    u64 magnitude = static_cast<u64>(value);
    if (value < 0) {
        push(buffer, '-');
        magnitude = u64{0} - magnitude;
    }
    reference_decimal(buffer, magnitude);
}

// Hexadecimal nibbles from the most significant, leading zeros dropped.
void reference_hexadecimal(Buffer& buffer, u64 value) {
    bool started = false;
    for (u32 i = 0; i < 16; i += 1) {
        u32 nibble = static_cast<u32>((value >> (60 - 4 * i)) & 0xF);
        started = started || nibble != 0 || i == 15;
        if (started) {
            push(buffer, reference_hex_digits[nibble]);
        }
    }
}

Buffer reference_padded(Text digits, u32 width, u8 fill_byte) {
    Buffer buffer = empty_buffer();
    if (width > digits.count) {
        push_repeated(buffer, fill_byte, width - digits.count);
    }
    push_text(buffer, digits);
    return buffer;
}

constexpr usize truncation_storage = 32;

enum class Format : u8 { signed_decimal, unsigned_decimal, hexadecimal, decimal_padded };

struct FormatCase {
    Format format;
    u64 value; // the bits of the i64 for signed_decimal
    u32 width;
    u8 fill;
    const char* expected;
};

// Decimal expansions of -2^63, 2^63 - 1 and 2^64 - 1; the padded forms by
// the stated width rule.
constexpr FormatCase truncation_cases[] = {
    {Format::signed_decimal, 0x8000000000000000, 0, ' ', "-9223372036854775808"},
    {Format::signed_decimal, 0x7FFFFFFFFFFFFFFF, 0, ' ', "9223372036854775807"},
    {Format::signed_decimal, 0xFFFFFFFFFFFFFFFF, 0, ' ', "-1"},
    {Format::unsigned_decimal, 0xFFFFFFFFFFFFFFFF, 0, ' ', "18446744073709551615"},
    {Format::unsigned_decimal, 0, 0, ' ', "0"},
    {Format::hexadecimal, 0xFFFFFFFFFFFFFFFF, 17, '0', "0" "ffff" "ffff" "ffff" "ffff"},
    {Format::hexadecimal, 0xFFFFFFFFFFFFFFFF, 17, ' ', " " "ffff" "ffff" "ffff" "ffff"},
    {Format::hexadecimal, 0x0123456789ABCDEF, 0, '0', "123456789abcdef"},
    {Format::hexadecimal, 0xAB, 30, ' ', "          " "          " "        " "ab"},
    {Format::decimal_padded, 42, 5, ' ', "   42"},
    {Format::decimal_padded, 0, 3, '0', "000"},
    {Format::decimal_padded, 0xFFFFFFFFFFFFFFFF, 22, '0', "00" "18446744073709551615"},
};

void apply_format(Writer& writer, const FormatCase& format_case) {
    switch (format_case.format) {
    case Format::signed_decimal:
        writer.signed_decimal(static_cast<i64>(format_case.value));
        return;
    case Format::unsigned_decimal:
        writer.unsigned_decimal(format_case.value);
        return;
    case Format::hexadecimal:
        writer.hexadecimal(format_case.value, format_case.width, format_case.fill);
        return;
    case Format::decimal_padded:
        writer.decimal_padded(format_case.value, format_case.width, format_case.fill);
        return;
    }
    trap(Fault::unreachable, MIR_SITE);
}

// Every storage size 0..24: the output is the longest prefix that fits,
// `truncated` is set exactly when the whole did not fit, nothing past the
// storage is written, and a further byte is written only into remaining room
// of an untruncated writer.
void test_writer_truncation(Test& test) {
    for (u32 c = 0; c < sizeof(truncation_cases) / sizeof(truncation_cases[0]); c += 1) {
        const FormatCase& format_case = truncation_cases[c];
        Text expected = text_of(format_case.expected);
        for (usize size = 0; size <= 24; size += 1) {
            u8 storage[truncation_storage] = {};
            for (usize i = 0; i < truncation_storage; i += 1) {
                storage[i] = sentinel;
            }
            MutableBytes span = {storage, size};
            Writer writer = writer_over(span);
            apply_format(writer, format_case);
            usize kept = minimum(size, expected.count);
            Result<Text> head = expected.first(kept);
            MIR_CHECK(test, head.status == Status::ok);
            MIR_CHECK(test, text_equal(writer.written(), head.value));
            MIR_CHECK(test, writer.truncated == (size < expected.count));
            usize before = writer.length;
            bool was_truncated = writer.truncated;
            writer.byte('x');
            if (was_truncated) {
                MIR_CHECK(test, writer.length == before && writer.truncated);
            } else if (before < size) {
                MIR_CHECK(test, writer.length == before + 1 && !writer.truncated && storage[before] == 'x');
            } else {
                MIR_CHECK(test, writer.length == before && writer.truncated);
            }
            writer.bytes(expected);
            MIR_CHECK(test, writer.length <= size);
            bool untouched = true;
            for (usize i = size; i < truncation_storage; i += 1) {
                untouched = untouched && storage[i] == sentinel;
            }
            MIR_CHECK(test, untouched);
        }
    }
}

// Decimal against the one-digit-at-a-time reference: every power of ten and
// its neighbours, every power of two and its predecessor, and generated
// values of every magnitude; signed over the same bits.
void check_decimal(u64 value, u32& disagreements) {
    u8 storage[truncation_storage] = {};
    MutableBytes span = {storage, truncation_storage};
    Writer writer = writer_over(span);
    writer.unsigned_decimal(value);
    Buffer expected = empty_buffer();
    reference_decimal(expected, value);
    if (!text_equal(writer.written(), view(expected)) || writer.truncated) {
        disagreements += 1;
    }
    Writer signed_writer = writer_over(span);
    signed_writer.signed_decimal(static_cast<i64>(value));
    Buffer signed_expected = empty_buffer();
    reference_signed_decimal(signed_expected, static_cast<i64>(value));
    if (!text_equal(signed_writer.written(), view(signed_expected)) || signed_writer.truncated) {
        disagreements += 1;
    }
}

void test_writer_decimal(Test& test) {
    u32 disagreements = 0;
    u64 power = 1;
    for (u32 k = 0; k <= 19; k += 1) {
        check_decimal(power - 1, disagreements);
        check_decimal(power, disagreements);
        check_decimal(power + 1, disagreements);
        if (k < 19) {
            power = power * 10;
        }
    }
    for (u32 k = 0; k < 64; k += 1) {
        u64 bit = u64{1} << k;
        check_decimal(bit - 1, disagreements);
        check_decimal(bit, disagreements);
    }
    check_decimal(u64_max, disagreements);
    Generator generator = {0x7E57'0005'0000'0002};
    for (u32 round = 0; round < 4000; round += 1) {
        u64 value = next_value(generator);
        u32 shift = static_cast<u32>(next_value(generator) >> 58);
        check_decimal(value >> shift, disagreements);
    }
    MIR_CHECK(test, disagreements == 0);
    // Literal spot checks.
    u8 storage[truncation_storage] = {};
    MutableBytes span = {storage, truncation_storage};
    Writer writer = writer_over(span);
    writer.signed_decimal(i64_min);
    MIR_CHECK(test, text_equal(writer.written(), literal("-9223372036854775808")));
    writer = writer_over(span);
    writer.signed_decimal(i64_max);
    MIR_CHECK(test, text_equal(writer.written(), literal("9223372036854775807")));
    writer = writer_over(span);
    writer.unsigned_decimal(0);
    MIR_CHECK(test, text_equal(writer.written(), literal("0")));
}

// Widths 0..17 (hexadecimal) and 0..22 (decimal) in both fills, against the
// reference digits padded by the width rule.
void test_writer_widths(Test& test) {
    constexpr u64 fixed[] = {0, 1, 0xF, 0x10, 0xFF, 0x100, 0xDEADBEEF, 0x0123456789ABCDEF, 0x8000000000000000, 0xFFFFFFFFFFFFFFFF};
    constexpr u8 fills[2] = {'0', ' '};
    Generator generator = {0x7E57'0005'0000'0003};
    u32 disagreements = 0;
    for (u32 round = 0; round < 210; round += 1) {
        u64 value = 0;
        if (round < sizeof(fixed) / sizeof(fixed[0])) {
            value = fixed[round];
        } else {
            u64 bits = next_value(generator);
            value = bits >> (next_value(generator) >> 58);
        }
        Buffer hex_digits = empty_buffer();
        reference_hexadecimal(hex_digits, value);
        Buffer decimal_digits = empty_buffer();
        reference_decimal(decimal_digits, value);
        for (u32 f = 0; f < 2; f += 1) {
            for (u32 width = 0; width <= 22; width += 1) {
                u8 storage[truncation_storage] = {};
                MutableBytes span = {storage, truncation_storage};
                if (width <= 17) {
                    Writer writer = writer_over(span);
                    writer.hexadecimal(value, width, fills[f]);
                    Buffer expected = reference_padded(view(hex_digits), width, fills[f]);
                    if (!text_equal(writer.written(), view(expected)) || writer.truncated) {
                        disagreements += 1;
                    }
                }
                Writer writer = writer_over(span);
                writer.decimal_padded(value, width, fills[f]);
                Buffer expected = reference_padded(view(decimal_digits), width, fills[f]);
                if (!text_equal(writer.written(), view(expected)) || writer.truncated) {
                    disagreements += 1;
                }
            }
        }
    }
    MIR_CHECK(test, disagreements == 0);
    u8 storage[truncation_storage] = {};
    MutableBytes span = {storage, truncation_storage};
    Writer writer = writer_over(span);
    writer.hexadecimal(0xDEADBEEF, 10, '0');
    MIR_CHECK(test, text_equal(writer.written(), literal("00deadbeef")));
    writer = writer_over(span);
    writer.hexadecimal(0, 0, '0');
    MIR_CHECK(test, text_equal(writer.written(), literal("0")));
    writer = writer_over(span);
    writer.hexadecimal(0xFF, 4, ' ');
    MIR_CHECK(test, text_equal(writer.written(), literal("  ff")));
}

void test_writer_bytes(Test& test) {
    u8 storage[16] = {};
    MutableBytes whole = {storage, 16};
    Writer fresh = writer_over(whole);
    MIR_CHECK(test, fresh.storage.data == storage && fresh.storage.count == 16 && fresh.length == 0 && !fresh.truncated);

    // No room: an empty append never truncates, the first byte does, and
    // the flag stays.
    MutableBytes none = {storage, 0};
    Writer writer = writer_over(none);
    Text nothing = {nullptr, 0};
    writer.bytes(nothing);
    writer.bytes(literal(""));
    MIR_CHECK(test, writer.length == 0 && !writer.truncated);
    writer.byte('a');
    MIR_CHECK(test, writer.length == 0 && writer.truncated);
    writer.bytes(nothing);
    MIR_CHECK(test, writer.truncated);

    // A partial append keeps what fits.
    MutableBytes five = {storage, 5};
    writer = writer_over(five);
    writer.bytes(literal("abc"));
    MIR_CHECK(test, text_equal(writer.written(), literal("abc")) && !writer.truncated);
    writer.bytes(literal("defg"));
    MIR_CHECK(test, text_equal(writer.written(), literal("abcde")) && writer.truncated);
    writer.byte('z');
    MIR_CHECK(test, text_equal(writer.written(), literal("abcde")));

    // Appending the writer's own output.
    writer = writer_over(whole);
    writer.bytes(literal("abc"));
    writer.bytes(writer.written());
    MIR_CHECK(test, text_equal(writer.written(), literal("abcabc")));
    writer.bytes(writer.written());
    MIR_CHECK(test, text_equal(writer.written(), literal("abcabcabcabc")) && !writer.truncated);
    writer.bytes(writer.written());
    MIR_CHECK(test, text_equal(writer.written(), literal("abcabcabcabcabca")) && writer.truncated);

    // A source in the unwritten tail overlapping the destination.
    writer = writer_over(whole);
    writer.bytes(literal("ab"));
    storage[4] = 'W';
    storage[5] = 'X';
    storage[6] = 'Y';
    storage[7] = 'Z';
    Text tail = {storage + 4, 4};
    writer.bytes(tail);
    MIR_CHECK(test, text_equal(writer.written(), literal("abWXYZ")));
}

// ---- Parsing reference --------------------------------------------------------

struct BaseCase {
    Base base;
    u32 radix;
};

constexpr BaseCase bases[4] = {
    {Base::binary, 2},
    {Base::octal, 8},
    {Base::decimal, 10},
    {Base::hexadecimal, 16},
};

// The digit value of a byte by its character ranges; 16 for none.
u32 reference_digit_value(u8 b) {
    if (b >= '0' && b <= '9') {
        return static_cast<u32>(b - '0');
    }
    if (b >= 'a' && b <= 'f') {
        return static_cast<u32>(10 + (b - 'a'));
    }
    if (b >= 'A' && b <= 'F') {
        return static_cast<u32>(10 + (b - 'A'));
    }
    return 16;
}

// Digits of `value` in `radix` by repeated division, lower case.
void reference_format(Buffer& buffer, u64 value, u32 radix) {
    u8 reversed[64] = {};
    u32 count = 0;
    u64 rest = value;
    do {
        reversed[count] = reference_hex_digits[rest % radix];
        rest = rest / radix;
        count += 1;
    } while (rest != 0);
    while (count > 0) {
        count -= 1;
        push(buffer, reversed[count]);
    }
}

// Adds one to the digit string, carrying; a carry out of the first digit
// prepends a '1'. Yields 2^64 from the digits of 2^64 - 1 in every base.
void reference_increment(Buffer& buffer, u32 radix) {
    usize i = buffer.count;
    while (i > 0) {
        i -= 1;
        u32 digit = reference_digit_value(buffer.bytes[i]) + 1;
        if (digit < radix) {
            buffer.bytes[i] = reference_hex_digits[digit];
            return;
        }
        buffer.bytes[i] = '0';
    }
    push_front(buffer, '1');
}

void test_parse_single_bytes(Test& test) {
    u32 disagreements = 0;
    for (u32 c = 0; c < 4; c += 1) {
        for (u32 b = 0; b < 256; b += 1) {
            u8 byte = static_cast<u8>(b);
            Text text = {&byte, 1};
            u32 digit = reference_digit_value(byte);
            Result<u64> parsed = parse_unsigned(text, bases[c].base);
            Result<i64> parsed_signed = parse_signed(text, bases[c].base);
            bool agrees = true;
            if (digit < bases[c].radix) {
                agrees = parsed.status == Status::ok && parsed.value == digit;
                agrees = agrees && parsed_signed.status == Status::ok && parsed_signed.value == static_cast<i64>(digit);
            } else {
                agrees = parsed.status == Status::invalid && parsed.value == 0;
                agrees = agrees && parsed_signed.status == Status::invalid && parsed_signed.value == 0;
            }
            // With a sign in front.
            u8 pair[2] = {'-', byte};
            Text negative = {pair, 2};
            Result<i64> parsed_negative = parse_signed(negative, bases[c].base);
            if (digit < bases[c].radix) {
                agrees = agrees && parsed_negative.status == Status::ok && parsed_negative.value == -static_cast<i64>(digit);
            } else {
                agrees = agrees && parsed_negative.status == Status::invalid;
            }
            if (!agrees) {
                disagreements += 1;
            }
        }
    }
    MIR_CHECK(test, disagreements == 0);
}

// In every base: 0, 1, 2^64 - 1 (also behind leading zeros and with a
// separator between every digit), 2^64 (limit, and invalid once followed by a
// foreign byte), and the i64 range edges through parse_signed.
void test_parse_boundaries(Test& test) {
    for (u32 c = 0; c < 4; c += 1) {
        Base base = bases[c].base;
        u32 radix = bases[c].radix;
        Result<u64> zero = parse_unsigned(literal("0"), base);
        MIR_CHECK(test, zero.status == Status::ok && zero.value == 0);
        Result<u64> one = parse_unsigned(literal("1"), base);
        MIR_CHECK(test, one.status == Status::ok && one.value == 1);

        Buffer maximum_digits = empty_buffer();
        reference_format(maximum_digits, u64_max, radix);
        Result<u64> maximum_value = parse_unsigned(view(maximum_digits), base);
        MIR_CHECK(test, maximum_value.status == Status::ok && maximum_value.value == u64_max);

        Buffer padded = empty_buffer();
        push_repeated(padded, '0', 30);
        push_text(padded, view(maximum_digits));
        Result<u64> padded_value = parse_unsigned(view(padded), base);
        MIR_CHECK(test, padded_value.status == Status::ok && padded_value.value == u64_max);

        if (maximum_digits.count * 2 - 1 <= buffer_capacity) {
            Buffer separated = empty_buffer();
            for (usize i = 0; i < maximum_digits.count; i += 1) {
                if (i != 0) {
                    push(separated, '\'');
                }
                push(separated, maximum_digits.bytes[i]);
            }
            Result<u64> separated_value = parse_unsigned(view(separated), base);
            MIR_CHECK(test, separated_value.status == Status::ok && separated_value.value == u64_max);
        }

        Buffer above = maximum_digits;
        reference_increment(above, radix);
        Result<u64> above_value = parse_unsigned(view(above), base);
        MIR_CHECK(test, above_value.status == Status::limit && above_value.value == 0);
        Buffer above_bad = above;
        push(above_bad, 'x');
        MIR_CHECK(test, parse_unsigned(view(above_bad), base).status == Status::invalid);
        Buffer above_times_radix = above;
        push(above_times_radix, '0');
        MIR_CHECK(test, parse_unsigned(view(above_times_radix), base).status == Status::limit);

        // i64: 2^63 - 1 parses, 2^63 is `limit`; -2^63 parses, -(2^63 + 1) is `limit`.
        Buffer high = empty_buffer();
        reference_format(high, static_cast<u64>(i64_max), radix);
        Result<i64> high_value = parse_signed(view(high), base);
        MIR_CHECK(test, high_value.status == Status::ok && high_value.value == i64_max);
        Buffer plus_high = empty_buffer();
        push(plus_high, '+');
        push_text(plus_high, view(high));
        Result<i64> plus_high_value = parse_signed(view(plus_high), base);
        MIR_CHECK(test, plus_high_value.status == Status::ok && plus_high_value.value == i64_max);
        Buffer over_high = empty_buffer();
        reference_format(over_high, u64{1} << 63, radix);
        Result<i64> over_high_value = parse_signed(view(over_high), base);
        MIR_CHECK(test, over_high_value.status == Status::limit && over_high_value.value == 0);
        Buffer low = empty_buffer();
        push(low, '-');
        push_text(low, view(over_high));
        Result<i64> low_value = parse_signed(view(low), base);
        MIR_CHECK(test, low_value.status == Status::ok && low_value.value == i64_min);
        Buffer under_low = empty_buffer();
        push(under_low, '-');
        reference_format(under_low, (u64{1} << 63) + 1, radix);
        Result<i64> under_low_value = parse_signed(view(under_low), base);
        MIR_CHECK(test, under_low_value.status == Status::limit && under_low_value.value == 0);
        Buffer under_maximum = empty_buffer();
        push(under_maximum, '-');
        push_text(under_maximum, view(above));
        MIR_CHECK(test, parse_signed(view(under_maximum), base).status == Status::limit);
    }
    // The increment reference against the decimal expansion of 2^64.
    Buffer decimal_above = empty_buffer();
    reference_format(decimal_above, u64_max, 10);
    reference_increment(decimal_above, 10);
    MIR_CHECK(test, text_equal(view(decimal_above), literal("18446744073709551616")));
}

void test_parse_round_trip(Test& test) {
    Generator generator = {0x7E57'0005'0000'0004};
    u32 disagreements = 0;
    for (u32 round = 0; round < 4000; round += 1) {
        u64 bits = next_value(generator);
        u64 value = bits >> (next_value(generator) >> 58);
        for (u32 c = 0; c < 4; c += 1) {
            Buffer digits = empty_buffer();
            reference_format(digits, value, bases[c].radix);
            Result<u64> parsed = parse_unsigned(view(digits), bases[c].base);
            if (parsed.status != Status::ok || parsed.value != value) {
                disagreements += 1;
            }
            // Upper-case letters for hexadecimal.
            Buffer upper = digits;
            for (usize i = 0; i < upper.count; i += 1) {
                if (upper.bytes[i] >= 'a' && upper.bytes[i] <= 'f') {
                    upper.bytes[i] = static_cast<u8>(upper.bytes[i] - 'a' + 'A');
                }
            }
            Result<u64> parsed_upper = parse_unsigned(view(upper), bases[c].base);
            if (parsed_upper.status != Status::ok || parsed_upper.value != value) {
                disagreements += 1;
            }
        }
        // The writer's output parses back.
        u8 storage[truncation_storage] = {};
        MutableBytes span = {storage, truncation_storage};
        Writer writer = writer_over(span);
        writer.unsigned_decimal(value);
        Result<u64> decimal = parse_unsigned(writer.written(), Base::decimal);
        writer = writer_over(span);
        writer.hexadecimal(value, 0, '0');
        Result<u64> hexadecimal = parse_unsigned(writer.written(), Base::hexadecimal);
        writer = writer_over(span);
        writer.signed_decimal(static_cast<i64>(value));
        Result<i64> signed_value = parse_signed(writer.written(), Base::decimal);
        bool agrees = decimal.status == Status::ok && decimal.value == value;
        agrees = agrees && hexadecimal.status == Status::ok && hexadecimal.value == value;
        agrees = agrees && signed_value.status == Status::ok && signed_value.value == static_cast<i64>(value);
        if (!agrees) {
            disagreements += 1;
        }
    }
    MIR_CHECK(test, disagreements == 0);
}

// A four-digit string in each base with an apostrophe in every subset of the
// three gaps (valid, same value), a doubled or tripled apostrophe in each gap,
// and leading, trailing and bare apostrophes (invalid), unsigned and signed.
struct SeparatorCase {
    Base base;
    const char* digits;
    u64 value;
};

constexpr SeparatorCase separator_cases[] = {
    {Base::binary, "1011", 11},
    {Base::octal, "1234", 668},
    {Base::decimal, "1234", 1234},
    {Base::hexadecimal, "1a2B", 0x1A2B},
};

void test_parse_separators(Test& test) {
    for (u32 c = 0; c < sizeof(separator_cases) / sizeof(separator_cases[0]); c += 1) {
        const SeparatorCase& separator_case = separator_cases[c];
        Text digits = text_of(separator_case.digits);
        Base base = separator_case.base;
        for (u32 mask = 0; mask < 8; mask += 1) {
            Buffer text = empty_buffer();
            for (u32 i = 0; i < 4; i += 1) {
                push(text, digits[i]);
                if (i < 3 && ((mask >> i) & 1) != 0) {
                    push(text, '\'');
                }
            }
            Result<u64> parsed = parse_unsigned(view(text), base);
            MIR_CHECK(test, parsed.status == Status::ok && parsed.value == separator_case.value);
            Buffer negative = empty_buffer();
            push(negative, '-');
            push_text(negative, view(text));
            Result<i64> parsed_negative = parse_signed(view(negative), base);
            MIR_CHECK(test, parsed_negative.status == Status::ok && parsed_negative.value == -static_cast<i64>(separator_case.value));
        }
        for (u32 gap = 0; gap < 3; gap += 1) {
            for (u32 repeat = 2; repeat <= 3; repeat += 1) {
                Buffer text = empty_buffer();
                for (u32 i = 0; i < 4; i += 1) {
                    push(text, digits[i]);
                    if (i == gap) {
                        push_repeated(text, '\'', repeat);
                    }
                }
                MIR_CHECK(test, parse_unsigned(view(text), base).status == Status::invalid);
                MIR_CHECK(test, parse_signed(view(text), base).status == Status::invalid);
            }
        }
        Buffer leading = empty_buffer();
        push(leading, '\'');
        push_text(leading, digits);
        MIR_CHECK(test, parse_unsigned(view(leading), base).status == Status::invalid);
        MIR_CHECK(test, parse_signed(view(leading), base).status == Status::invalid);
        Buffer trailing = empty_buffer();
        push_text(trailing, digits);
        push(trailing, '\'');
        MIR_CHECK(test, parse_unsigned(view(trailing), base).status == Status::invalid);
        MIR_CHECK(test, parse_signed(view(trailing), base).status == Status::invalid);
        Buffer sign_then_separator = empty_buffer();
        push(sign_then_separator, '-');
        push_text(sign_then_separator, view(leading));
        MIR_CHECK(test, parse_signed(view(sign_then_separator), base).status == Status::invalid);
        Buffer separator_then_sign = empty_buffer();
        push(separator_then_sign, '\'');
        push(separator_then_sign, '-');
        push_text(separator_then_sign, digits);
        MIR_CHECK(test, parse_signed(view(separator_then_sign), base).status == Status::invalid);
        MIR_CHECK(test, parse_unsigned(literal("'"), base).status == Status::invalid);
        MIR_CHECK(test, parse_unsigned(literal("''"), base).status == Status::invalid);
        MIR_CHECK(test, parse_unsigned(literal(""), base).status == Status::invalid);
        MIR_CHECK(test, parse_signed(literal(""), base).status == Status::invalid);
    }
}

struct UnsignedCase {
    const char* text;
    Base base;
    Status status;
    u64 value;
};

constexpr UnsignedCase unsigned_cases[] = {
    {"18446744073709551615", Base::decimal, Status::ok, 0xFFFFFFFFFFFFFFFF},
    {"18446744073709551616", Base::decimal, Status::limit, 0},
    {"000000000000000000000000000018446744073709551615", Base::decimal, Status::ok, 0xFFFFFFFFFFFFFFFF},
    {"0000000000000000000000000000000000000001", Base::decimal, Status::ok, 1},
    {"18'446'744'073'709'551'615", Base::decimal, Status::ok, 0xFFFFFFFFFFFFFFFF},
    {"18'446'744'073'709'551'616", Base::decimal, Status::limit, 0},
    {"18'446'744'073'709'551'616'", Base::decimal, Status::invalid, 0},
    {"18''446'744'073'709'551'616", Base::decimal, Status::invalid, 0},
    // An ill-formed text is `invalid` whatever its magnitude.
    {"99999999999999999999", Base::decimal, Status::limit, 0},
    {"99999999999999999999x", Base::decimal, Status::invalid, 0},
    {"x99999999999999999999", Base::decimal, Status::invalid, 0},
    {"9999999999x9999999999", Base::decimal, Status::invalid, 0},
    {"99999999999999999999'", Base::decimal, Status::invalid, 0},
    {"9999'9999'9999'9999'9999", Base::decimal, Status::limit, 0},
    {"9999'9999'9999'9999''9999", Base::decimal, Status::invalid, 0},
    {"99999999999999999999999999999999999999999999999999999999999999999", Base::decimal, Status::limit, 0},
    {"1" "0000000" "0000000" "0000000", Base::octal, Status::ok, 0x8000000000000000},
    {"1" "7777777" "7777777" "7777777", Base::octal, Status::ok, 0xFFFFFFFFFFFFFFFF},
    {"2" "0000000" "0000000" "0000000", Base::octal, Status::limit, 0},
    {"2" "0000000" "0000000" "0000009", Base::octal, Status::invalid, 0},
    {"777", Base::octal, Status::ok, 511},
    {"10", Base::binary, Status::ok, 2},
    {"ffffffffffffffff", Base::hexadecimal, Status::ok, 0xFFFFFFFFFFFFFFFF},
    {"FFFFFFFFFFFFFFFF", Base::hexadecimal, Status::ok, 0xFFFFFFFFFFFFFFFF},
    {"ffff'ffff'ffff'ffff", Base::hexadecimal, Status::ok, 0xFFFFFFFFFFFFFFFF},
    {"10000000000000000", Base::hexadecimal, Status::limit, 0},
    {"10000000000000000g", Base::hexadecimal, Status::invalid, 0},
    {"abcdef", Base::hexadecimal, Status::ok, 0xABCDEF},
    {"ABCDEF", Base::hexadecimal, Status::ok, 0xABCDEF},
    {"DeAdBeEf", Base::hexadecimal, Status::ok, 0xDEADBEEF},
    {"fF'fF", Base::hexadecimal, Status::ok, 0xFFFF},
    {"0x10", Base::hexadecimal, Status::invalid, 0},
    {"0b1", Base::binary, Status::invalid, 0},
    {"2", Base::binary, Status::invalid, 0},
    {"8", Base::octal, Status::invalid, 0},
    {"a", Base::decimal, Status::invalid, 0},
    {"A", Base::decimal, Status::invalid, 0},
    {"g", Base::hexadecimal, Status::invalid, 0},
    {"G", Base::hexadecimal, Status::invalid, 0},
    {"-1", Base::decimal, Status::invalid, 0},
    {"+1", Base::decimal, Status::invalid, 0},
    {"-0", Base::decimal, Status::invalid, 0},
    {" 1", Base::decimal, Status::invalid, 0},
    {"1 ", Base::decimal, Status::invalid, 0},
    {"1_000", Base::decimal, Status::invalid, 0},
};

struct SignedCase {
    const char* text;
    Base base;
    Status status;
    i64 value;
};

constexpr SignedCase signed_cases[] = {
    {"0", Base::decimal, Status::ok, 0},
    {"-0", Base::decimal, Status::ok, 0},
    {"+0", Base::decimal, Status::ok, 0},
    {"1", Base::decimal, Status::ok, 1},
    {"-1", Base::decimal, Status::ok, -1},
    {"+1", Base::decimal, Status::ok, 1},
    {"9223372036854775807", Base::decimal, Status::ok, i64_max},
    {"+9223372036854775807", Base::decimal, Status::ok, i64_max},
    {"9223372036854775808", Base::decimal, Status::limit, 0},
    {"+9223372036854775808", Base::decimal, Status::limit, 0},
    {"-9223372036854775808", Base::decimal, Status::ok, i64_min},
    {"-9223372036854775809", Base::decimal, Status::limit, 0},
    {"-9'223'372'036'854'775'808", Base::decimal, Status::ok, i64_min},
    {"-18446744073709551615", Base::decimal, Status::limit, 0},
    {"-18446744073709551616", Base::decimal, Status::limit, 0},
    {"-99999999999999999999", Base::decimal, Status::limit, 0},
    {"-99999999999999999999x", Base::decimal, Status::invalid, 0},
    {"+99999999999999999999 ", Base::decimal, Status::invalid, 0},
    {"-", Base::decimal, Status::invalid, 0},
    {"+", Base::decimal, Status::invalid, 0},
    {"--1", Base::decimal, Status::invalid, 0},
    {"++1", Base::decimal, Status::invalid, 0},
    {"+-1", Base::decimal, Status::invalid, 0},
    {"-+1", Base::decimal, Status::invalid, 0},
    {"1-", Base::decimal, Status::invalid, 0},
    {"1-1", Base::decimal, Status::invalid, 0},
    {" -1", Base::decimal, Status::invalid, 0},
    {"- 1", Base::decimal, Status::invalid, 0},
    {"-'1", Base::decimal, Status::invalid, 0},
    {"'-1", Base::decimal, Status::invalid, 0},
    {"-1'", Base::decimal, Status::invalid, 0},
    {"-1'0", Base::decimal, Status::ok, -10},
    {"", Base::decimal, Status::invalid, 0},
    {"7fff" "ffff" "ffff" "ffff", Base::hexadecimal, Status::ok, i64_max},
    {"-8000" "0000" "0000" "0000", Base::hexadecimal, Status::ok, i64_min},
    {"8000" "0000" "0000" "0000", Base::hexadecimal, Status::limit, 0},
    {"-8000" "0000" "0000" "0001", Base::hexadecimal, Status::limit, 0},
    {"-7FFF" "FFFF" "FFFF" "FFFF", Base::hexadecimal, Status::ok, -i64_max},
    {"-ff", Base::hexadecimal, Status::ok, -255},
    {"-FF", Base::hexadecimal, Status::ok, -255},
    {"7777777" "7777777" "7777777", Base::octal, Status::ok, i64_max},
    {"-1" "0000000" "0000000" "0000000", Base::octal, Status::ok, i64_min},
    {"1" "0000000" "0000000" "0000000", Base::octal, Status::limit, 0},
    {"-1" "0000000" "0000000" "0000001", Base::octal, Status::limit, 0},
    {"-101", Base::binary, Status::ok, -5},
    {"-12", Base::binary, Status::invalid, 0},
};

void test_parse_cases(Test& test) {
    for (u32 c = 0; c < sizeof(unsigned_cases) / sizeof(unsigned_cases[0]); c += 1) {
        const UnsignedCase& parse_case = unsigned_cases[c];
        Result<u64> parsed = parse_unsigned(text_of(parse_case.text), parse_case.base);
        MIR_CHECK(test, parsed.status == parse_case.status && parsed.value == parse_case.value);
    }
    for (u32 c = 0; c < sizeof(signed_cases) / sizeof(signed_cases[0]); c += 1) {
        const SignedCase& parse_case = signed_cases[c];
        Result<i64> parsed = parse_signed(text_of(parse_case.text), parse_case.base);
        MIR_CHECK(test, parsed.status == parse_case.status && parsed.value == parse_case.value);
    }
}

// Binary edges, built rather than typed: 63 ones is 2^63 - 1, 64 ones
// 2^64 - 1, 65 ones `limit`; '-' then '1' and 63 zeros is -2^63, '1' and 63
// zeros is 2^63.
void test_parse_binary_edges(Test& test) {
    Buffer ones = empty_buffer();
    push_repeated(ones, '1', 63);
    Result<i64> high = parse_signed(view(ones), Base::binary);
    MIR_CHECK(test, high.status == Status::ok && high.value == i64_max);
    push(ones, '1');
    Result<u64> maximum_value = parse_unsigned(view(ones), Base::binary);
    MIR_CHECK(test, maximum_value.status == Status::ok && maximum_value.value == u64_max);
    MIR_CHECK(test, parse_signed(view(ones), Base::binary).status == Status::limit);
    push(ones, '1');
    MIR_CHECK(test, parse_unsigned(view(ones), Base::binary).status == Status::limit);
    push(ones, '2');
    MIR_CHECK(test, parse_unsigned(view(ones), Base::binary).status == Status::invalid);

    Buffer power = empty_buffer();
    push(power, '1');
    push_repeated(power, '0', 63);
    Result<u64> power_value = parse_unsigned(view(power), Base::binary);
    MIR_CHECK(test, power_value.status == Status::ok && power_value.value == (u64{1} << 63));
    MIR_CHECK(test, parse_signed(view(power), Base::binary).status == Status::limit);
    Buffer low = empty_buffer();
    push(low, '-');
    push_text(low, view(power));
    Result<i64> low_value = parse_signed(view(low), Base::binary);
    MIR_CHECK(test, low_value.status == Status::ok && low_value.value == i64_min);
}

const TestCase text_cases[] = {
    {"text_ordering_and_equality", test_ordering_and_equality},
    {"text_prefix_suffix_and_find_over_pairs", test_prefix_suffix_and_find_over_pairs},
    {"text_find_every_position", test_find_every_position},
    {"text_find_absent_longer_and_empty", test_find_absent_longer_and_empty},
    {"text_find_byte_alignments", test_find_byte_alignments},
    {"text_find_generated", test_find_generated},
    {"text_utf8_one_and_two_bytes", test_utf8_one_and_two_bytes},
    {"text_utf8_three_byte_boundaries", test_utf8_three_byte_boundaries},
    {"text_utf8_four_byte_e0", test_utf8_four_byte_e0},
    {"text_utf8_four_byte_ed", test_utf8_four_byte_ed},
    {"text_utf8_four_byte_ef", test_utf8_four_byte_ef},
    {"text_utf8_four_byte_f0", test_utf8_four_byte_f0},
    {"text_utf8_four_byte_f4", test_utf8_four_byte_f4},
    {"text_utf8_four_byte_f5", test_utf8_four_byte_f5},
    {"text_utf8_round_trip", test_utf8_round_trip},
    {"text_utf8_encode_refuses", test_utf8_encode_refuses},
    {"text_utf8_empty", test_utf8_empty},
    {"text_utf8_published_vectors", test_utf8_published_vectors},
    {"text_utf8_concatenation", test_utf8_concatenation},
    {"text_writer_truncation", test_writer_truncation},
    {"text_writer_decimal", test_writer_decimal},
    {"text_writer_widths", test_writer_widths},
    {"text_writer_bytes", test_writer_bytes},
    {"text_parse_single_bytes", test_parse_single_bytes},
    {"text_parse_boundaries", test_parse_boundaries},
    {"text_parse_round_trip", test_parse_round_trip},
    {"text_parse_separators", test_parse_separators},
    {"text_parse_cases", test_parse_cases},
    {"text_parse_binary_edges", test_parse_binary_edges},
};

} // namespace

extern const Span<const TestCase> text_tests = {text_cases, sizeof(text_cases) / sizeof(text_cases[0])};

} // namespace mir::core
