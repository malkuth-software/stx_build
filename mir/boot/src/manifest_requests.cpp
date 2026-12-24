// The manifest module's only uses of STXlib requests that are not yet on
// mir/requests. Each request is used in exactly one function here, written
// against the interface MANIFEST-MODULE.md states (from MANIFEST.md 10.2):
//   R17 (S1) read_toml                  stxlib/json_toml.hpp
//   R17 (J2) value_position, name_position   JsonDocument::position, name_position
//   R16 (M1) check_members              stxlib::json_check_members
//   R18 (W1) CanonicalWriter            JsonWriter's canonical mode
// When a request lands under other names, this file alone changes.

#include "manifest_internal.hpp"

#include "stxlib/json_toml.hpp" // R17: not yet on mir/requests

namespace mir::boot {

namespace {

// R17's errors in 1.5's classes (MANIFEST.md 10.2, the table under S1).
// A failure that belongs to no input gives no class.
struct TomlClass final {
    bool input{false};
    ManifestClass error_class{ManifestClass::bad_value};
};

TomlClass toml_class_of(const stxlib::JsonTomlError error) noexcept {
    TomlClass result{};
    result.input = true;
    switch (error) {
    case stxlib::JsonTomlError::input_too_large: result.error_class = ManifestClass::too_large; return result;
    case stxlib::JsonTomlError::byte_order_mark: result.error_class = ManifestClass::byte_order_mark; return result;
    case stxlib::JsonTomlError::line_too_long: result.error_class = ManifestClass::line_too_long; return result;
    case stxlib::JsonTomlError::invalid_utf8: result.error_class = ManifestClass::bad_utf8; return result;
    case stxlib::JsonTomlError::forbidden_byte: result.error_class = ManifestClass::bad_byte; return result;
    case stxlib::JsonTomlError::missing_version: result.error_class = ManifestClass::missing_format; return result;
    case stxlib::JsonTomlError::invalid_version: result.error_class = ManifestClass::bad_format; return result;
    case stxlib::JsonTomlError::unsupported_version:
        result.error_class = ManifestClass::unsupported_format;
        return result;
    case stxlib::JsonTomlError::root_key: result.error_class = ManifestClass::root_key; return result;
    case stxlib::JsonTomlError::expected_key: result.error_class = ManifestClass::expected_key; return result;
    case stxlib::JsonTomlError::quoted_key: result.error_class = ManifestClass::quoted_key; return result;
    case stxlib::JsonTomlError::key_too_long: result.error_class = ManifestClass::bad_key; return result;
    case stxlib::JsonTomlError::dotted_key: result.error_class = ManifestClass::dotted_key; return result;
    case stxlib::JsonTomlError::dotted_header: result.error_class = ManifestClass::dotted_header; return result;
    case stxlib::JsonTomlError::expected_bracket: result.error_class = ManifestClass::expected_bracket; return result;
    case stxlib::JsonTomlError::expected_equals: result.error_class = ManifestClass::expected_equals; return result;
    case stxlib::JsonTomlError::duplicate_name: result.error_class = ManifestClass::duplicate_key; return result;
    case stxlib::JsonTomlError::duplicate_table: result.error_class = ManifestClass::duplicate_table; return result;
    case stxlib::JsonTomlError::expected_value: result.error_class = ManifestClass::expected_value; return result;
    case stxlib::JsonTomlError::unsupported_string:
        result.error_class = ManifestClass::unsupported_string;
        return result;
    case stxlib::JsonTomlError::invalid_escape: result.error_class = ManifestClass::bad_escape; return result;
    case stxlib::JsonTomlError::unterminated_string:
        result.error_class = ManifestClass::unterminated_string;
        return result;
    case stxlib::JsonTomlError::string_too_long: result.error_class = ManifestClass::string_too_long; return result;
    case stxlib::JsonTomlError::invalid_number: result.error_class = ManifestClass::bad_number; return result;
    case stxlib::JsonTomlError::nested_array: result.error_class = ManifestClass::nested_array; return result;
    case stxlib::JsonTomlError::expected_separator:
        result.error_class = ManifestClass::expected_separator;
        return result;
    case stxlib::JsonTomlError::line_end_in_inline_table:
        result.error_class = ManifestClass::newline_in_inline_table;
        return result;
    case stxlib::JsonTomlError::trailing_comma: result.error_class = ManifestClass::trailing_comma; return result;
    case stxlib::JsonTomlError::content_after_value:
        result.error_class = ManifestClass::trailing_content;
        return result;
    case stxlib::JsonTomlError::depth_exceeded: result.error_class = ManifestClass::depth_limit; return result;
    case stxlib::JsonTomlError::element_limit_exceeded:
    case stxlib::JsonTomlError::member_limit_exceeded:
    case stxlib::JsonTomlError::value_limit_exceeded:
        result.error_class = ManifestClass::count_limit;
        return result;
    case stxlib::JsonTomlError::unexpected_end: result.error_class = ManifestClass::unexpected_end; return result;
    case stxlib::JsonTomlError::none:
    case stxlib::JsonTomlError::invalid_limits:
    case stxlib::JsonTomlError::out_of_memory:
    case stxlib::JsonTomlError::block_too_small:
    case stxlib::JsonTomlError::misuse:
    case stxlib::JsonTomlError::internal:
        break;
    }
    result.input = false;
    return result;
}

// 1.4's first table, given to R17 as JsonLimits are given to the JSON reader.
constexpr stxlib::JsonTomlLimits manifest_toml_limits() noexcept {
    stxlib::JsonTomlLimits limits{};
    limits.input_bytes = manifest_input_limit;
    limits.line_bytes = 4096;
    limits.key_bytes = 64;
    limits.string_bytes = 4096;
    limits.depth = 8;
    limits.elements = 65536;
    limits.members = 256;
    limits.values = 262144;
    return limits;
}

constexpr u64 accepted_formats[] = {1};

} // namespace

void read_toml(const View<char> bytes, TomlRead& read) noexcept {
    const stxlib::JsonTomlLimits limits = manifest_toml_limits();
    stxlib::JsonTomlVersion version{};
    version.key = "format";
    version.accepted = View<u64>(accepted_formats);
    stxlib::JsonTomlReadResult result = stxlib::json_toml_read(bytes, limits, version);
    stxlib::JsonDocument* document = result.document();
    if (document != nullptr) {
        read.outcome = TomlOutcome::tree;
        read.tree = static_cast<JsonDocument&&>(*document);
        return;
    }
    const stxlib::JsonTomlFailure* failure = result.failure();
    const TomlClass translated = toml_class_of((*failure).error);
    if (!translated.input) {
        const bool memory = (*failure).error == stxlib::JsonTomlError::out_of_memory;
        read.outcome = TomlOutcome::fault;
        read.fault = Optional<stxlib::ErrorRecord>::of(
            manifest_fault(memory ? stxlib::ErrorKind::out_of_memory : stxlib::ErrorKind::internal_failure));
        return;
    }
    read.outcome = TomlOutcome::failure;
    read.failure.error_class = translated.error_class;
    if (translated.error_class == ManifestClass::too_large) {
        read.failure.position = JsonPosition{0, 0, 0};
    } else {
        read.failure.position = byte_position(bytes, (*failure).position.byte_offset);
    }
    read.failure.keypath.clear();
}

JsonPosition value_position(const JsonDocument& document, const JsonRef value) noexcept {
    const JsonPosition position = document.position(value); // J2
    return position;
}

JsonPosition name_position(const JsonDocument& document, const JsonRef member_value) noexcept {
    const JsonPosition position = document.name_position(member_value); // J2
    return position;
}

bool check_members(const JsonDocument& document, const JsonRef object, const View<MemberName> names,
                   MemberMatches& matches) noexcept {
    stxlib::JsonMemberName set[name_capacity]{};
    if (names.count() > name_capacity) return false;
    for (usize i = 0; i < names.count(); ++i) {
        set[i].name = names[i].name;
        set[i].required = names[i].required;
    }
    const stxlib::JsonMemberCheck check = stxlib::json_check_members(
        document, object, View<stxlib::JsonMemberName>(set, names.count()),
        stxlib::MutableView<u32>(matches.member_names, member_capacity),
        stxlib::MutableView<u32>(matches.absent_required, name_capacity)); // M1
    matches.members = check.members;
    matches.absent = check.absent;
    for (u32 i = 0; i < matches.members; ++i) {
        if (matches.member_names[i] == stxlib::json_member_unknown) matches.member_names[i] = member_unknown;
    }
    return true;
}

CanonicalWriter::CanonicalWriter(stxlib::Utf8String& output, const usize byte_limit) noexcept
    : writer_(output, byte_limit, stxlib::JsonWriterMode::canonical) {} // W1

} // namespace mir::boot
