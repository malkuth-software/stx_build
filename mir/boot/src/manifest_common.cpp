// The manifest module's shared pieces: class names and records, positions,
// the word and path rules of MANIFEST.md 3.1, vocabularies, the failure
// builder and the tree queries.

#include "manifest_internal.hpp"

#include "stxlib/ascii.hpp"
#include "stxlib/numeric_text.hpp"
#include "stxlib/search.hpp"

namespace mir::boot {

namespace {

constexpr TextView class_names[] = {
    "too-large", "byte-order-mark", "line-too-long", "bad-utf8", "bad-byte", "missing-format", "bad-format",
    "unsupported-format", "root-key", "expected-key", "quoted-key", "bad-key", "dotted-key", "dotted-header",
    "expected-bracket", "expected-equals", "duplicate-key", "duplicate-table", "expected-value", "unsupported-string", "bad-escape",
    "unterminated-string", "string-too-long", "bad-number", "nested-array", "expected-separator",
    "newline-in-inline-table", "trailing-comma", "trailing-content", "depth-limit", "count-limit",
    "unexpected-end",
    "unknown-section", "unknown-key", "mir-program-forbids", "wrong-type", "missing-key", "conflicting-keys",
    "bad-name", "reserved-name", "bad-path", "bad-extension", "bad-value", "bad-condition", "duplicate-value",
    "link-without-os", "header-outside-interface", "source-in-include", "bad-epochs-step", "empty-target",
    "duplicate-name", "unknown-reference", "declared-later", "wrong-kind", "self-reference",
    "duplicate-reference", "qualified-own-package", "unknown-feature", "unknown-dependency", "unknown-step",
    "step-owned-twice", "unowned-output", "duplicate-output", "include-name-collision", "duplicate-path",
    "path-case-collision",
    "canonical-too-large",
    "not-canonical", "lock-invalid", "lock-limit", "lock-seal", "lock-stale", "lock-mismatch",
    "revision-unreachable", "fragment-invalid", "distillate-invalid",
};
constexpr usize class_count = sizeof(class_names) / sizeof(class_names[0]);
static_assert(class_count == static_cast<usize>(ManifestClass::distillate_invalid) + 1,
              "one name per class");

bool is_limit_class(const ManifestClass error_class) noexcept {
    const bool limit = error_class == ManifestClass::too_large || error_class == ManifestClass::line_too_long ||
                       error_class == ManifestClass::bad_key || error_class == ManifestClass::string_too_long ||
                       error_class == ManifestClass::depth_limit || error_class == ManifestClass::count_limit ||
                       error_class == ManifestClass::canonical_too_large || error_class == ManifestClass::lock_limit;
    return limit;
}

bool is_lower_digit_underscore(const char c) noexcept {
    const bool admitted = stxlib::is_ascii_lower(c) || stxlib::is_ascii_digit(c) || c == '_';
    return admitted;
}

bool is_upper_digit_underscore(const char c) noexcept {
    const bool admitted = stxlib::is_ascii_upper(c) || stxlib::is_ascii_digit(c) || c == '_';
    return admitted;
}

bool is_program_name_byte(const char c) noexcept {
    const bool admitted = stxlib::is_ascii_alnum(c) || c == '_' || c == '.' || c == '+' || c == '-';
    return admitted;
}

bool is_lower_hex_digit(const char c) noexcept {
    const bool admitted = stxlib::is_ascii_digit(c) || (c >= 'a' && c <= 'f');
    return admitted;
}

// Bytes a path may not hold besides controls and space (3.1).
bool is_forbidden_path_byte(const char c) noexcept {
    const bool forbidden = c == '"' || c == '\\' || c == '#' || c == '<' || c == '>' || c == ':' || c == '|' ||
                           c == '?' || c == '*';
    return forbidden;
}

// A Windows device name (CON, PRN, AUX, NUL, COM1-9, LPT1-9), compared
// case-insensitively, as a segment's stem before its first '.'.
bool is_device_stem(const TextView segment) noexcept {
    usize stem = 0;
    while (stem < segment.count() && segment.data()[stem] != '.') ++stem;
    const TextView name = sub_text(segment, 0, stem);
    const bool three = stxlib::equals_ignoring_ascii_case(name, "con") ||
                       stxlib::equals_ignoring_ascii_case(name, "prn") ||
                       stxlib::equals_ignoring_ascii_case(name, "aux") ||
                       stxlib::equals_ignoring_ascii_case(name, "nul");
    if (three) return true;
    if (name.count() != 4) return false;
    const TextView head = sub_text(name, 0, 3);
    const char last = name.data()[3];
    const bool numbered = (stxlib::equals_ignoring_ascii_case(head, "com") ||
                           stxlib::equals_ignoring_ascii_case(head, "lpt")) &&
                          last >= '1' && last <= '9';
    return numbered;
}

bool is_path_segment(const TextView segment) noexcept {
    if (segment.count() == 0 || segment.count() > 255) return false;
    if (segment == TextView(".") || segment == TextView("..")) return false;
    if (segment.data()[segment.count() - 1] == '.') return false;
    if (is_device_stem(segment)) return false;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Classes and records.

TextView manifest_class_name_t::operator()(const ManifestClass error_class) const noexcept {
    const usize index = static_cast<usize>(error_class);
    if (index >= class_count) return TextView("internal");
    return class_names[index];
}

bool is_syntax_class_t::operator()(const ManifestClass error_class) const noexcept {
    const bool syntax = static_cast<u8>(error_class) <= static_cast<u8>(ManifestClass::unexpected_end);
    return syntax;
}

stxlib::ErrorRecord manifest_failure_record_t::operator()(const ManifestFailure& failure,
                                                          const ManifestSubject subject) const noexcept {
    stxlib::ErrorKind kind = stxlib::ErrorKind::invalid_argument;
    if (is_limit_class(failure.error_class)) kind = stxlib::ErrorKind::limit_exceeded;
    if (failure.error_class == ManifestClass::unsupported_format) kind = stxlib::ErrorKind::unsupported;
    stxlib::ErrorDetail detail{};
    const usize offset = failure.position.byte_offset;
    detail.code = offset > stxlib::u32_max ? stxlib::u32_max : static_cast<u32>(offset);
    detail.message = manifest_class_name(failure.error_class);
    if (subject == ManifestSubject::canonical) {
        const stxlib::ErrorRecord record = stxlib::ErrorRecord::make(kind, "mir.canonical.read", detail);
        return record;
    }
    const stxlib::ErrorRecord record = stxlib::ErrorRecord::make(kind, "mir.manifest.read", detail);
    return record;
}

stxlib::ErrorRecord manifest_fault(const stxlib::ErrorKind kind) noexcept {
    const stxlib::ErrorRecord record = stxlib::ErrorRecord::make(kind, "mir.manifest.read");
    return record;
}

namespace {

stxlib::OperationStatus append_unsigned(stxlib::Utf8String& line, const u64 value) noexcept {
    char digits[24]{};
    const stxlib::Formatted formatted = stxlib::format_unsigned(stxlib::MutableView<char>(digits), value);
    const TextView* text = formatted.text();
    if (text == nullptr) return stxlib::OperationStatus::failure(manifest_fault(stxlib::ErrorKind::internal_failure));
    const stxlib::OperationStatus status = line.append(*text);
    return status;
}

} // namespace

stxlib::OperationStatus render_manifest_failure_t::operator()(const TextView file, const ManifestFailure& failure,
                                                              stxlib::Utf8String& line) const noexcept {
    stxlib::OperationStatus status = line.assign(file);
    if (status.failed()) return status;
    status = line.append(":");
    if (status.failed()) return status;
    status = append_unsigned(line, failure.position.line);
    if (status.failed()) return status;
    status = line.append(":");
    if (status.failed()) return status;
    status = append_unsigned(line, failure.position.column);
    if (status.failed()) return status;
    status = line.append(": ");
    if (status.failed()) return status;
    status = line.append(manifest_class_name(failure.error_class));
    if (status.failed()) return status;
    if (failure.keypath.empty()) return status;
    status = line.append(": ");
    if (status.failed()) return status;
    status = line.append(failure.keypath.view());
    return status;
}

// ---------------------------------------------------------------------------
// Keypath.

TextView Keypath::view() const& noexcept {
    const TextView text = sub_text(TextView(), 0, 0);
    if (count_ == 0) return text;
    const stxlib::OperationResult<TextView> validated = stxlib::validate_utf8(bytes_, count_);
    const TextView* checked = validated.value();
    if (checked == nullptr) return text;
    return *checked;
}

bool Keypath::append_key(const TextView key) noexcept {
    const usize dot = count_ == 0 ? 0 : 1;
    if (static_cast<usize>(count_) + dot + key.count() > keypath_capacity) return false;
    if (dot == 1) {
        bytes_[count_] = '.';
        count_ = count_ + 1;
    }
    for (usize i = 0; i < key.count(); ++i) {
        bytes_[count_] = key.data()[i];
        count_ = count_ + 1;
    }
    return true;
}

bool Keypath::append_index(const u32 index) noexcept {
    char digits[16]{};
    const stxlib::Formatted formatted = stxlib::format_unsigned(stxlib::MutableView<char>(digits), index);
    const TextView* text = formatted.text();
    if (text == nullptr) return false;
    if (static_cast<usize>(count_) + (*text).count() + 2 > keypath_capacity) return false;
    bytes_[count_] = '[';
    count_ = count_ + 1;
    for (usize i = 0; i < (*text).count(); ++i) {
        bytes_[count_] = (*text).data()[i];
        count_ = count_ + 1;
    }
    bytes_[count_] = ']';
    count_ = count_ + 1;
    return true;
}

// ---------------------------------------------------------------------------
// Positions.

JsonPosition byte_position(const View<char> bytes, const usize offset) noexcept {
    JsonPosition position{};
    position.byte_offset = offset;
    usize line = 1;
    usize line_start = 0;
    const usize end = offset < bytes.count() ? offset : bytes.count();
    for (usize i = 0; i < end; ++i) {
        if (bytes[i] == '\n') {
            line = line + 1;
            line_start = i + 1;
        }
    }
    position.line = static_cast<u32>(line);
    position.column = static_cast<u32>(offset - line_start + 1);
    return position;
}

// ---------------------------------------------------------------------------
// Text.

TextView sub_text(const TextView text, const usize from, const usize count) noexcept {
    const TextView empty{};
    if (from > text.count() || count > text.count() - from) return empty;
    if (count == 0) return empty;
    const stxlib::OperationResult<TextView> piece = stxlib::validate_utf8(text.data() + from, count);
    const TextView* checked = piece.value();
    if (checked == nullptr) return empty;
    return *checked;
}

bool starts_with_text(const TextView text, const TextView prefix) noexcept {
    const bool starts = stxlib::starts_with(text, prefix);
    return starts;
}

bool ends_with_text(const TextView text, const TextView suffix) noexcept {
    const bool ends = stxlib::ends_with(text, suffix);
    return ends;
}

TextView extension_of(const TextView path) noexcept {
    usize at = path.count();
    while (at > 0) {
        const char c = path.data()[at - 1];
        if (c == '/') break;
        if (c == '.') {
            const TextView extension = sub_text(path, at - 1, path.count() - (at - 1));
            return extension;
        }
        at = at - 1;
    }
    const TextView none{};
    return none;
}

bool equal_folded(const TextView left, const TextView right) noexcept {
    const bool equal = stxlib::equals_ignoring_ascii_case(left, right);
    return equal;
}

bool path_at_or_below(const TextView inner, const TextView outer) noexcept {
    if (inner == outer) return true;
    if (inner.count() <= outer.count()) return false;
    const bool below = stxlib::starts_with(inner, outer) && inner.data()[outer.count()] == '/';
    return below;
}

bool path_at_or_below_folded(const TextView inner, const TextView outer) noexcept {
    if (equal_folded(inner, outer)) return true;
    if (inner.count() <= outer.count()) return false;
    const bool below = stxlib::starts_with_ignoring_ascii_case(inner, outer) && inner.data()[outer.count()] == '/';
    return below;
}

bool is_name(const TextView text) noexcept {
    if (text.count() == 0 || text.count() > 64) return false;
    if (!stxlib::is_ascii_lower(text.data()[0])) return false;
    for (usize i = 1; i < text.count(); ++i) {
        if (!is_lower_digit_underscore(text.data()[i])) return false;
    }
    return true;
}

bool is_feature_value(const TextView text) noexcept {
    if (text.count() == 0 || text.count() > 64) return false;
    const char first = text.data()[0];
    if (!stxlib::is_ascii_lower(first) && !stxlib::is_ascii_digit(first)) return false;
    for (usize i = 1; i < text.count(); ++i) {
        if (!is_lower_digit_underscore(text.data()[i])) return false;
    }
    return true;
}

ReferenceParts split_reference(const TextView reference) noexcept {
    ReferenceParts parts{};
    usize dot = 0;
    while (dot < reference.count() && reference.data()[dot] != '.') ++dot;
    if (dot == reference.count()) {
        parts.name = reference;
        return parts;
    }
    parts.qualifier = sub_text(reference, 0, dot);
    parts.name = sub_text(reference, dot + 1, reference.count() - dot - 1);
    return parts;
}

bool is_reference(const TextView text) noexcept {
    usize dots = 0;
    for (usize i = 0; i < text.count(); ++i) {
        if (text.data()[i] == '.') dots = dots + 1;
    }
    if (dots > 1) return false;
    const ReferenceParts parts = split_reference(text);
    if (dots == 0) return is_name(parts.name);
    const bool valid = is_name(parts.qualifier) && is_name(parts.name);
    return valid;
}

bool is_environment_key(const TextView text) noexcept {
    if (text.count() == 0) return false;
    const char first = text.data()[0];
    if (!stxlib::is_ascii_upper(first) && first != '_') return false;
    for (usize i = 1; i < text.count(); ++i) {
        if (!is_upper_digit_underscore(text.data()[i])) return false;
    }
    return true;
}

bool is_reserved_environment_key(const TextView text) noexcept {
    const bool reserved = text == TextView("PATH") || stxlib::starts_with(text, "MIR_") ||
                          stxlib::starts_with(text, "QEMU_") || stxlib::starts_with(text, "ASAN_") ||
                          stxlib::starts_with(text, "UBSAN_") || stxlib::starts_with(text, "TSAN_") ||
                          stxlib::starts_with(text, "LSAN_");
    return reserved;
}

bool is_define(const TextView text) noexcept {
    usize equals = 0;
    while (equals < text.count() && text.data()[equals] != '=') ++equals;
    if (equals == 0) return false;
    const char first = text.data()[0];
    if (!stxlib::is_ascii_alpha(first) && first != '_') return false;
    for (usize i = 1; i < equals; ++i) {
        const char c = text.data()[i];
        if (!stxlib::is_ascii_alnum(c) && c != '_') return false;
    }
    for (usize i = equals + 1; i < text.count(); ++i) {
        const u8 c = stxlib::ascii_byte(text.data()[i]);
        if (c < 0x21 || c > 0x7e) return false;
    }
    return true;
}

bool is_word(const TextView text) noexcept {
    if (text.count() == 0) return false;
    for (usize i = 0; i < text.count(); ++i) {
        const u8 c = stxlib::ascii_byte(text.data()[i]);
        if (c <= 0x20 || c == 0x7f) return false;
    }
    return true;
}

bool is_url(const TextView text) noexcept {
    const bool scheme = stxlib::starts_with(text, "https://") || stxlib::starts_with(text, "ssh://") ||
                        stxlib::starts_with(text, "file://");
    if (!scheme) return false;
    const bool spaced = stxlib::contains(text, " ");
    return !spaced;
}

bool is_revision(const TextView text) noexcept {
    if (text.count() != 40 && text.count() != 64) return false;
    for (usize i = 0; i < text.count(); ++i) {
        if (!is_lower_hex_digit(text.data()[i])) return false;
    }
    return true;
}

bool is_path(const TextView text) noexcept {
    if (text.count() == 0 || text.count() > 1024) return false;
    const char first = text.data()[0];
    if (first == '/' || first == '-') return false;
    for (usize i = 0; i < text.count(); ++i) {
        const char c = text.data()[i];
        const u8 b = stxlib::ascii_byte(c);
        if (b <= 0x20 || b == 0x7f) return false;
        if (is_forbidden_path_byte(c)) return false;
    }
    usize start = 0;
    while (start <= text.count()) {
        usize end = start;
        while (end < text.count() && text.data()[end] != '/') ++end;
        const TextView segment = sub_text(text, start, end - start);
        if (end == start || !is_path_segment(segment)) return false;
        start = end + 1;
    }
    return true;
}

bool is_output_name(const TextView text) noexcept {
    if (!is_path(text)) return false;
    const bool slashed = stxlib::contains(text, "/");
    return !slashed;
}

bool is_program_name(const TextView text) noexcept {
    if (text.count() == 0) return false;
    for (usize i = 0; i < text.count(); ++i) {
        if (!is_program_name_byte(text.data()[i])) return false;
    }
    return true;
}

bool is_epochs_literal(const TextView text) noexcept {
    if (text.count() == 0 || text.count() > 3) return false;
    u32 value = 0;
    for (usize i = 0; i < text.count(); ++i) {
        const char c = text.data()[i];
        if (!stxlib::is_ascii_digit(c)) return false;
        value = value * 10 + static_cast<u32>(c - '0');
    }
    if (text.count() > 1 && text.data()[0] == '0') return false;
    return value <= 255;
}

bool is_policy_word(const TextView text) noexcept {
    if (!is_word(text)) return false;
    const bool definition_or_file = stxlib::starts_with(text, "-D") || stxlib::starts_with(text, "-U") ||
                                    stxlib::starts_with(text, "-I") || stxlib::starts_with(text, "-L") ||
                                    stxlib::starts_with(text, "-l") || stxlib::starts_with(text, "-i") ||
                                    stxlib::starts_with(text, "--sysroot") || stxlib::contains(text, "/") ||
                                    stxlib::contains(text, "\\");
    return !definition_or_file;
}

// ---------------------------------------------------------------------------
// Vocabularies.

u32 vocabulary_index(const Vocabulary& vocabulary, const TextView value) noexcept {
    for (u32 i = 0; i < vocabulary.count; ++i) {
        if (vocabulary.values[i] == value) return i;
    }
    return member_unknown;
}

TextView role_by_extension(const TextView name) noexcept {
    const TextView extension = extension_of(name);
    const bool source = extension == TextView(".c") || extension == TextView(".cpp") ||
                        extension == TextView(".cc") || extension == TextView(".cxx") ||
                        extension == TextView(".cppm") || extension == TextView(".S") || extension == TextView(".s");
    if (source) return TextView("source");
    const bool header = extension == TextView(".h") || extension == TextView(".hpp") ||
                        extension == TextView(".hh") || extension == TextView(".hxx");
    if (header) return TextView("header");
    if (extension == TextView(".inc")) return TextView("private");
    if (extension == TextView(".a") || extension == TextView(".lib")) return TextView("archive");
    return TextView("data");
}

// ---------------------------------------------------------------------------
// The failure builder.

void FailureBuilder::push_key(const TextView key) noexcept {
    Segment segment{};
    segment.kind = SegmentKind::key;
    segment.key = key;
    const bool pushed = path_.push(segment);
    if (!pushed) {
        const bool recorded = fault(stxlib::ErrorKind::internal_failure);
        (void)recorded;
    }
}

void FailureBuilder::push_index(const u32 index) noexcept {
    Segment segment{};
    segment.kind = SegmentKind::index;
    segment.index = index;
    const bool pushed = path_.push(segment);
    if (!pushed) {
        const bool recorded = fault(stxlib::ErrorKind::internal_failure);
        (void)recorded;
    }
}

void FailureBuilder::pop() noexcept { path_.remove_last(); }

bool FailureBuilder::fill_keypath(Keypath& keypath) const noexcept {
    keypath.clear();
    const View<Segment> segments = path_.view();
    for (usize i = 0; i < segments.count(); ++i) {
        const Segment& segment = segments[i];
        bool appended = false;
        if (segment.kind == SegmentKind::key) {
            appended = keypath.append_key(segment.key);
        } else {
            appended = keypath.append_index(segment.index);
        }
        if (!appended) return false;
    }
    return true;
}

bool FailureBuilder::fail_at(const ManifestClass error_class, const JsonPosition position) noexcept {
    if (failed_ || fault_.present()) return false;
    failure_.error_class = error_class;
    failure_.position = position;
    failure_.keypath.clear();
    failure_.inner_class = error_class;
    const bool positional = is_syntax_class(error_class) || error_class == ManifestClass::canonical_too_large ||
                            error_class == ManifestClass::not_canonical;
    if (!positional) {
        if (!fill_keypath(failure_.keypath)) return fault(stxlib::ErrorKind::internal_failure);
    }
    failed_ = true;
    return false;
}

bool FailureBuilder::fail_value(const ManifestClass error_class, const JsonRef value) noexcept {
    const JsonPosition reported = value_position(tree_, value);
    const JsonPosition position = byte_position(bytes_, reported.byte_offset);
    return fail_at(error_class, position);
}

bool FailureBuilder::fail_name(const ManifestClass error_class, const JsonRef member_value) noexcept {
    const JsonPosition reported = name_position(tree_, member_value);
    const JsonPosition position = byte_position(bytes_, reported.byte_offset);
    return fail_at(error_class, position);
}

bool FailureBuilder::fail_missing(const JsonRef table, const TextView key, const bool table_is_root) noexcept {
    push_key(key);
    bool result = false;
    if (table_is_root) {
        result = fail_at(ManifestClass::missing_key, root_position);
    } else {
        result = fail_value(ManifestClass::missing_key, table);
    }
    pop();
    return result;
}

bool FailureBuilder::fault(const stxlib::ErrorKind kind) noexcept {
    if (fault_.present()) return false;
    fault_ = Optional<stxlib::ErrorRecord>::of(manifest_fault(kind));
    failed_ = false;
    return false;
}

// ---------------------------------------------------------------------------
// Tree queries.

bool is_string(const JsonDocument& tree, const JsonRef value) noexcept { return tree.is(value, JsonKind::string); }

TextView string_of(const JsonDocument& tree, const JsonRef value) noexcept {
    const Optional<TextView> text = tree.text(value);
    const TextView empty{};
    const TextView result = text.value_or(empty);
    return result;
}

bool is_boolean(const JsonDocument& tree, const JsonRef value) noexcept { return tree.is(value, JsonKind::boolean); }

bool boolean_of(const JsonDocument& tree, const JsonRef value) noexcept {
    const Optional<bool> flag = tree.boolean(value);
    return flag.value_or(false);
}

bool is_integer(const JsonDocument& tree, const JsonRef value) noexcept {
    if (!tree.is(value, JsonKind::number)) return false;
    const Optional<u64> number = tree.unsigned_integer(value);
    return number.present();
}

u64 integer_of(const JsonDocument& tree, const JsonRef value) noexcept {
    const Optional<u64> number = tree.unsigned_integer(value);
    return number.value_or(0);
}

bool is_object(const JsonDocument& tree, const JsonRef value) noexcept { return tree.is(value, JsonKind::object); }

bool is_array(const JsonDocument& tree, const JsonRef value) noexcept { return tree.is(value, JsonKind::array); }

Optional<JsonRef> member_of(const JsonDocument& tree, const JsonRef object, const TextView name) noexcept {
    const Optional<JsonRef> member = tree.member(object, name);
    return member;
}

bool read_canonical_back(const TextView canonical, JsonDocument& document) noexcept {
    stxlib::JsonLimits limits{};
    limits.input_bytes = canonical_output_limit;
    limits.depth = 9;
    limits.values = 1u << 22;
    limits.members = 1u << 16;
    limits.string_bytes = 4096;
    limits.number_bytes = 16;
    stxlib::JsonReadResult read = JsonDocument::read(canonical, limits);
    JsonDocument* read_document = read.document();
    if (read_document == nullptr) return false;
    document = static_cast<JsonDocument&&>(*read_document);
    return true;
}

} // namespace mir::boot
