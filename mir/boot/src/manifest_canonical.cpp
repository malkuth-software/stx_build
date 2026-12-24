// Identities (MANIFEST.md 2.6), the canonical-JSON parser (2.7), the lock
// (section 4) with its reading checks and the writer of
// `seedbuild lock --stxlib`, fragments (6.2) and distillates (3.11).
//
// Every digest is blake3_identity's (manifest_requests.cpp). Every walk of a
// document runs over an explicit InlineVector stack bounded by the format's
// depth (2.7: nine open containers), never by recursion.

#include "manifest_internal.hpp"

#include "stxlib/ascii.hpp"
#include "stxlib/numeric_text.hpp"
#include "stxlib/search.hpp"

namespace mir::boot {

namespace {

constexpr u64 integer_limit = 9007199254740991ull; // 2^53 - 1 (2.1)
constexpr usize lock_repository_limit = 1024;

View<char> chars(const TextView text) noexcept {
    const View<char> bytes(text.data(), text.count());
    return bytes;
}

// The canonical bytes of one value of a canonical document.
bool canonical_bytes(const JsonDocument& document, const JsonRef value, stxlib::Utf8String& bytes) noexcept {
    if (bytes.assign("").failed()) return false;
    CanonicalWriter output(bytes, canonical_output_limit);
    output.writer().copy(document, value);
    return output.writer().status().succeeded();
}

ManifestFailure not_canonical_at(const usize offset) noexcept {
    ManifestFailure failure{};
    failure.error_class = ManifestClass::not_canonical;
    failure.inner_class = ManifestClass::not_canonical;
    failure.position.byte_offset = offset;
    failure.position.line = 1;
    failure.position.column = static_cast<u32>(offset + 1);
    return failure;
}

// --- 2.7, step 2: the value model -------------------------------------------------

struct ModelFrame final {
    JsonRef container{};
    bool object{false};
    Optional<JsonRef> next{};
    TextView previous_name{};
    bool named{false};
};

constexpr usize canonical_depth = 9;

bool holds_control(const TextView text) noexcept {
    for (usize i = 0; i < text.count(); ++i) {
        const u8 c = stxlib::ascii_byte(text.data()[i]);
        if (c < 0x20 || c == 0x7f) return true;
    }
    return false;
}

bool holds_non_ascii(const TextView text) noexcept {
    for (usize i = 0; i < text.count(); ++i) {
        if (!stxlib::is_ascii(text.data()[i])) return true;
    }
    return false;
}

// The first value or name that breaks 2.1's model, as its byte offset; or
// usize_max when the document is in the model.
usize value_model_offset(const JsonDocument& document) noexcept {
    const JsonRef root = document.root();
    if (!document.is(root, JsonKind::object)) return value_position(document, root).byte_offset;
    stxlib::InlineVector<ModelFrame, canonical_depth> stack{};
    ModelFrame first{};
    first.container = root;
    first.object = true;
    first.next = document.first_child(root);
    if (!stack.push(static_cast<ModelFrame&&>(first))) return 0;
    while (!stack.empty()) {
        ModelFrame& frame = *stack.last();
        if (!frame.next.present()) {
            stack.remove_last();
            continue;
        }
        const JsonRef value = *frame.next.value();
        frame.next = document.next_sibling(value);
        if (frame.object) {
            const TextView name = document.key(value);
            const usize at = name_position(document, value).byte_offset;
            if (holds_control(name) || holds_non_ascii(name)) return at;
            if (frame.named && stxlib::compare_text(frame.previous_name, name) >= 0) return at;
            frame.previous_name = name;
            frame.named = true;
        }
        const JsonKind kind = document.kind(value);
        const usize at = value_position(document, value).byte_offset;
        if (kind == JsonKind::null_value) return at;
        if (kind == JsonKind::number) {
            const Optional<u64> number = document.unsigned_integer(value);
            if (!number.present() || *number.value() > integer_limit) return at;
        }
        if (kind == JsonKind::string && holds_control(string_of(document, value))) return at;
        if (kind == JsonKind::object || kind == JsonKind::array) {
            if (stack.count() >= canonical_depth - 1) return at; // a container at depth 9
            ModelFrame inner{};
            inner.container = value;
            inner.object = kind == JsonKind::object;
            inner.next = document.first_child(value);
            if (!stack.push(static_cast<ModelFrame&&>(inner))) return at;
        }
    }
    return stxlib::usize_max;
}

// Reads and checks; on success `document` holds the tree.
bool read_strict(const View<char> bytes, JsonDocument& document, ManifestFailure& failure,
                 Optional<stxlib::ErrorRecord>& fault) noexcept {
    CanonicalJson read{};
    read_canonical_json(bytes, read);
    if (read.outcome == TomlOutcome::fault) {
        fault = read.fault;
        return false;
    }
    if (read.outcome == TomlOutcome::failure) {
        failure = not_canonical_at(read.offset);
        return false;
    }
    const usize model = value_model_offset(read.document);
    if (model != stxlib::usize_max) {
        failure = not_canonical_at(model);
        return false;
    }
    // Step 3: the form. Written again in canonical mode, the bytes must be
    // the input's.
    stxlib::Utf8String again{};
    if (!canonical_bytes(read.document, read.document.root(), again)) {
        fault = Optional<stxlib::ErrorRecord>::of(manifest_fault(stxlib::ErrorKind::out_of_memory));
        return false;
    }
    const TextView written = again.view();
    const usize shorter = written.count() < bytes.count() ? written.count() : bytes.count();
    for (usize i = 0; i < shorter; ++i) {
        if (written.data()[i] != bytes[i]) {
            failure = not_canonical_at(i);
            return false;
        }
    }
    if (written.count() != bytes.count()) {
        failure = not_canonical_at(shorter);
        return false;
    }
    document = static_cast<JsonDocument&&>(read.document);
    return true;
}

CanonicalRead strict_result(const View<char> bytes) noexcept {
    JsonDocument document{};
    ManifestFailure failure{};
    Optional<stxlib::ErrorRecord> fault{};
    if (!read_strict(bytes, document, failure, fault)) {
        if (fault.present()) return CanonicalRead::from_fault(*fault.value());
        return CanonicalRead::from_failure(failure);
    }
    return CanonicalRead::from_document(static_cast<JsonDocument&&>(document));
}

// --- hex -------------------------------------------------------------------------------

bool is_identity_hex(const TextView text) noexcept {
    if (text.count() != 2 * identity_bytes) return false;
    for (usize i = 0; i < text.count(); ++i) {
        const char c = text.data()[i];
        if (!stxlib::is_ascii_digit(c) && !(c >= 'a' && c <= 'f')) return false;
    }
    return true;
}

bool identity_matches(const Identity& identity, const TextView hex) noexcept {
    stxlib::Utf8String text{};
    if (append_identity_hex(identity, text).failed()) return false;
    return text.view() == hex;
}

} // namespace

// --- identities ------------------------------------------------------------------------

bool identity_equal_t::operator()(const Identity& left, const Identity& right) const noexcept {
    for (usize i = 0; i < identity_bytes; ++i) {
        if (left.bytes[i] != right.bytes[i]) return false;
    }
    return true;
}

stxlib::OperationStatus append_identity_hex_t::operator()(const Identity& identity,
                                                          stxlib::Utf8String& text) const noexcept {
    stxlib::IntegerFormat format{};
    format.base = stxlib::Base::hexadecimal;
    format.minimum_digits = 2;
    format.letters = stxlib::Letters::lower;
    for (usize i = 0; i < identity_bytes; ++i) {
        char digits[4]{};
        const stxlib::Formatted formatted =
            stxlib::format_unsigned(stxlib::MutableView<char>(digits), identity.bytes[i], format);
        const TextView* pair = formatted.text();
        if (pair == nullptr) return stxlib::OperationStatus::failure(manifest_fault(stxlib::ErrorKind::internal_failure));
        const stxlib::OperationStatus status = text.append(*pair);
        if (status.failed()) return status;
    }
    return stxlib::OperationStatus::success();
}

Identity manifest_identity_t::operator()(const ManifestDocument& document) const noexcept {
    return blake3_identity(chars(document.canonical()));
}

stxlib::OperationStatus target_identities_t::operator()(const ManifestDocument& document,
                                                        stxlib::Vector<Identity>& identities) const noexcept {
    identities.clear();
    const JsonDocument& tree = document.canonical_tree();
    const Optional<JsonRef> targets = member_of(tree, tree.root(), "target");
    if (!targets.present()) return stxlib::OperationStatus::success();
    Optional<JsonRef> element = tree.first_child(*targets.value());
    stxlib::Utf8String bytes{};
    while (element.present()) {
        if (!canonical_bytes(tree, *element.value(), bytes)) {
            return stxlib::OperationStatus::failure(manifest_fault(stxlib::ErrorKind::out_of_memory));
        }
        Identity identity = blake3_identity(chars(bytes.view()));
        const stxlib::OperationStatus pushed = identities.push(static_cast<Identity&&>(identity));
        if (pushed.failed()) return pushed;
        element = tree.next_sibling(*element.value());
    }
    return stxlib::OperationStatus::success();
}

Identity policy_identity_t::operator()(const PolicyTable& table) const noexcept {
    return blake3_identity(chars(table.canonical()));
}

// --- 2.7 -------------------------------------------------------------------------------

CanonicalRead read_canonical_t::operator()(const View<char> bytes) const noexcept { return strict_result(bytes); }

CanonicalRead read_distillate_t::operator()(const View<char> bytes) const noexcept { return strict_result(bytes); }

CanonicalRead read_fragment_t::operator()(const View<char> bytes) const noexcept {
    JsonDocument document{};
    ManifestFailure failure{};
    Optional<stxlib::ErrorRecord> fault{};
    if (!read_strict(bytes, document, failure, fault)) {
        if (fault.present()) return CanonicalRead::from_fault(*fault.value());
        return CanonicalRead::from_failure(failure);
    }
    {
        FailureBuilder failures(bytes, document);
        if (!check_fragment_schema(failures)) {
            if (failures.faulted()) return CanonicalRead::from_fault(*failures.fault());
            ManifestFailure inner = failures.failure();
            inner.inner_class = inner.error_class;
            inner.error_class = ManifestClass::fragment_invalid;
            return CanonicalRead::from_failure(inner);
        }
    }
    return CanonicalRead::from_document(static_cast<JsonDocument&&>(document));
}

stxlib::OperationStatus render_fragment_failure_t::operator()(const TextView step, const TextView output,
                                                              const ManifestFailure& failure,
                                                              stxlib::Utf8String& line) const noexcept {
    stxlib::Utf8String file{};
    const bool named = file.append("fragment-invalid: ").succeeded() && file.append(step).succeeded() &&
                       file.append("/").succeeded() && file.append(output).succeeded();
    if (!named) return stxlib::OperationStatus::failure(manifest_fault(stxlib::ErrorKind::out_of_memory));
    ManifestFailure inner = failure;
    inner.error_class = failure.inner_class;
    return render_manifest_failure(file.view(), inner, line);
}

// --- URLs and declarations ---------------------------------------------------------------

stxlib::OperationStatus normalize_url_t::operator()(const TextView url, stxlib::Utf8String& normalized) const noexcept {
    stxlib::OperationStatus status = normalized.assign("");
    if (status.failed()) return status;
    const usize scheme_end = stxlib::find(url, "://");
    if (scheme_end >= url.count()) return normalized.assign(url);
    usize host_end = scheme_end + 3;
    while (host_end < url.count() && url.data()[host_end] != '/') ++host_end;
    char lowered[1024]{};
    if (host_end > sizeof(lowered)) return stxlib::OperationStatus::failure(manifest_fault(stxlib::ErrorKind::invalid_argument));
    for (usize i = 0; i < host_end; ++i) lowered[i] = stxlib::ascii_lower(url.data()[i]);
    const stxlib::OperationResult<TextView> head = stxlib::validate_utf8(lowered, host_end);
    if (head.value() == nullptr) return head.status();
    usize end = url.count();
    if (end > host_end && url.data()[end - 1] == '/') end = end - 1;
    const TextView rest = sub_text(url, host_end, end - host_end);
    if (ends_with_text(rest, ".git")) end = end - 4;
    status = normalized.append(*head.value());
    if (status.failed()) return status;
    return normalized.append(sub_text(url, host_end, end - host_end));
}

namespace {

// The array `declared` digests for MIR's programs (section 4, as ruled):
// one `dependencies` object, as though one manifest declared it,
// [{"stxlib":{"branch":<branch>,"features":{},"git":<url>,"package":"stxlib"}}].
void write_implicit_declaration(stxlib::JsonWriter& w, const TextView url, const TextView branch) noexcept {
    w.begin_array();
    w.begin_object();
    w.key("stxlib");
    w.begin_object();
    w.key("branch");
    w.string(branch);
    w.key("features");
    w.begin_object();
    w.end_object();
    w.key("git");
    w.string(url);
    w.key("package");
    w.string("stxlib");
    w.end_object();
    w.end_object();
    w.end_array();
}

} // namespace

stxlib::OperationResult<Identity> implicit_declared_t::operator()(const ProgramTableRow0& row) const noexcept {
    stxlib::Utf8String url{};
    const stxlib::OperationStatus normalized = normalize_url(row.url, url);
    if (normalized.failed()) return stxlib::OperationResult<Identity>::failure(*normalized.error());
    stxlib::Utf8String bytes{};
    {
        CanonicalWriter output(bytes, canonical_output_limit);
        write_implicit_declaration(output.writer(), url.view(), row.branch);
        if (output.writer().status().failed()) {
            return stxlib::OperationResult<Identity>::failure(manifest_fault(stxlib::ErrorKind::out_of_memory));
        }
    }
    return stxlib::OperationResult<Identity>::success(blake3_identity(chars(bytes.view())));
}

stxlib::OperationResult<Identity> package_declared_t::operator()(
    const View<const ManifestDocument*> manifests) const noexcept {
    stxlib::Utf8String bytes{};
    {
        CanonicalWriter output(bytes, canonical_output_limit);
        stxlib::JsonWriter& w = output.writer();
        w.begin_array();
        for (usize i = 0; i < manifests.count(); ++i) {
            const JsonDocument& tree = (*manifests[i]).canonical_tree();
            const Optional<JsonRef> dependencies = member_of(tree, tree.root(), "dependencies");
            if (dependencies.present()) {
                w.copy(tree, *dependencies.value());
            } else {
                w.begin_object();
                w.end_object();
            }
        }
        w.end_array();
        if (w.status().failed()) {
            return stxlib::OperationResult<Identity>::failure(manifest_fault(stxlib::ErrorKind::out_of_memory));
        }
    }
    return stxlib::OperationResult<Identity>::success(blake3_identity(chars(bytes.view())));
}

// --- the lock writer -----------------------------------------------------------------------

namespace {

void write_lock_value(stxlib::JsonWriter& w, const TextView declared, const TextView url, const TextView branch,
                      const TextView revision, const TextView package, const TextView manifest) noexcept {
    w.begin_object();
    w.key("declared");
    w.string(declared);
    w.key("format");
    w.unsigned_integer(1);
    w.key("repositories");
    w.begin_array();
    w.begin_object();
    w.key("manifests");
    w.begin_object();
    w.key(package);
    w.string(manifest);
    w.end_object();
    w.key("requested");
    w.begin_object();
    w.key("branch");
    w.string(branch);
    w.end_object();
    w.key("rev");
    w.string(revision);
    w.key("url");
    w.string(url);
    w.end_object();
    w.end_array();
    w.end_object();
}

} // namespace

stxlib::OperationStatus write_stxlib_lock_t::operator()(const ProgramTableRow0& row, const TextView revision,
                                                        const TextView package, const Identity& manifest,
                                                        stxlib::Utf8String& lock) const noexcept {
    if (!is_revision(revision) || !is_name(package)) {
        return stxlib::OperationStatus::failure(manifest_fault(stxlib::ErrorKind::invalid_argument));
    }
    stxlib::Utf8String url{};
    stxlib::OperationStatus status = normalize_url(row.url, url);
    if (status.failed()) return status;
    const stxlib::OperationResult<Identity> declared = implicit_declared(row);
    if (declared.value() == nullptr) return declared.status();
    stxlib::Utf8String declared_hex{};
    stxlib::Utf8String manifest_hex{};
    status = append_identity_hex(*declared.value(), declared_hex);
    if (status.failed()) return status;
    status = append_identity_hex(manifest, manifest_hex);
    if (status.failed()) return status;
    // The seal: BLAKE3-256 of the canonical bytes of the lock value.
    stxlib::Utf8String value{};
    {
        CanonicalWriter output(value, canonical_output_limit);
        write_lock_value(output.writer(), declared_hex.view(), url.view(), row.branch, revision, package,
                         manifest_hex.view());
        status = output.writer().status();
        if (status.failed()) return status;
    }
    stxlib::Utf8String seal_hex{};
    status = append_identity_hex(blake3_identity(chars(value.view())), seal_hex);
    if (status.failed()) return status;
    status = lock.assign("");
    if (status.failed()) return status;
    CanonicalWriter output(lock, canonical_output_limit);
    stxlib::JsonWriter& w = output.writer();
    w.begin_object();
    w.key("lock");
    write_lock_value(w, declared_hex.view(), url.view(), row.branch, revision, package, manifest_hex.view());
    w.key("seal");
    w.string(seal_hex.view());
    w.end_object();
    return w.status();
}

// --- the lock reader -----------------------------------------------------------------------

namespace {

constexpr MemberName lock_root_names[] = {{"lock", true}, {"seal", true}};
constexpr MemberName lock_value_names[] = {{"declared", true}, {"format", true}, {"repositories", true}};
constexpr MemberName repository_names[] = {{"manifests", true}, {"requested", true}, {"rev", true}, {"url", true}};
constexpr MemberName requested_names[] = {{"branch", false}, {"rev", false}, {"tag", false}};

struct LockReader final {
    FailureBuilder& f;
    const JsonDocument& tree;
    const LockExpectation& expectation;
    LockDocument& lock;
};

bool lock_invalid_value(LockReader& r, const JsonRef value) noexcept {
    return r.f.fail_value(ManifestClass::lock_invalid, value);
}

// Exactly the names given (M1): an unknown member at its name, an absent
// one at the table.
bool exact_members(LockReader& r, const JsonRef table, const View<MemberName> names, const bool root) noexcept {
    if (!is_object(r.tree, table)) return lock_invalid_value(r, table);
    MemberMatches matches{};
    if (!check_members(r.tree, table, names, matches)) return r.f.fault(stxlib::ErrorKind::internal_failure);
    Optional<JsonRef> member = r.tree.first_child(table);
    u32 index = 0;
    while (member.present()) {
        if (matches.member_names[index] == member_unknown) {
            r.f.push_key(r.tree.key(*member.value()));
            return r.f.fail_name(ManifestClass::lock_invalid, *member.value());
        }
        member = r.tree.next_sibling(*member.value());
        index = index + 1;
    }
    if (matches.absent > 0) {
        r.f.push_key(names[matches.absent_required[0]].name);
        if (root) return r.f.fail_at(ManifestClass::lock_invalid, JsonPosition{0, 1, 1});
        return r.f.fail_value(ManifestClass::lock_invalid, table);
    }
    return true;
}

bool hex_member(LockReader& r, const JsonRef table, const TextView key) noexcept {
    const JsonRef value = *member_of(r.tree, table, key).value();
    r.f.push_key(key);
    if (!is_string(r.tree, value) || !is_identity_hex(string_of(r.tree, value))) return lock_invalid_value(r, value);
    r.f.pop();
    return true;
}

bool normalized_url(const TextView url) noexcept {
    if (!is_url(url)) return false;
    stxlib::Utf8String normalized{};
    if (normalize_url(url, normalized).failed()) return false;
    return normalized.view() == url;
}

bool check_repository(LockReader& r, const JsonRef repository, const u32 index) noexcept {
    LockRepository entry{};
    if (!exact_members(r, repository, View<MemberName>(repository_names), false)) return false;
    // manifests: package name -> 64 hex digits
    const JsonRef manifests = *member_of(r.tree, repository, "manifests").value();
    r.f.push_key("manifests");
    if (!is_object(r.tree, manifests)) return lock_invalid_value(r, manifests);
    entry.first_manifest = static_cast<u32>(LockDocumentAccess::manifests(r.lock).count());
    Optional<JsonRef> member = r.tree.first_child(manifests);
    while (member.present()) {
        const JsonRef value = *member.value();
        const TextView package = r.tree.key(value);
        r.f.push_key(package);
        if (!is_name(package)) return r.f.fail_name(ManifestClass::lock_invalid, value);
        if (!is_string(r.tree, value) || !is_identity_hex(string_of(r.tree, value))) return lock_invalid_value(r, value);
        LockManifest manifest{};
        manifest.package = package;
        manifest.identity = string_of(r.tree, value);
        if (LockDocumentAccess::manifests(r.lock).push(static_cast<LockManifest&&>(manifest)).failed()) {
            return r.f.fault(stxlib::ErrorKind::out_of_memory);
        }
        entry.manifest_count = entry.manifest_count + 1;
        r.f.pop();
        member = r.tree.next_sibling(value);
    }
    r.f.pop();
    // requested: exactly one of branch, rev and tag
    const JsonRef requested = *member_of(r.tree, repository, "requested").value();
    r.f.push_key("requested");
    if (!exact_members(r, requested, View<MemberName>(requested_names), false)) return false;
    if (r.tree.child_count(requested) != 1) return lock_invalid_value(r, requested);
    const JsonRef pin = *r.tree.first_child(requested).value();
    const TextView pin_key = r.tree.key(pin);
    r.f.push_key(pin_key);
    if (!is_string(r.tree, pin)) return lock_invalid_value(r, pin);
    if (pin_key == TextView("rev") && !is_revision(string_of(r.tree, pin))) return lock_invalid_value(r, pin);
    entry.requested = string_of(r.tree, pin);
    entry.requested_kind = pin_key == TextView("branch") ? Requested::branch
                                                         : (pin_key == TextView("tag") ? Requested::tag : Requested::rev);
    r.f.pop();
    r.f.pop();
    const JsonRef rev = *member_of(r.tree, repository, "rev").value();
    r.f.push_key("rev");
    if (!is_string(r.tree, rev) || !is_revision(string_of(r.tree, rev))) return lock_invalid_value(r, rev);
    r.f.pop();
    const JsonRef url = *member_of(r.tree, repository, "url").value();
    r.f.push_key("url");
    if (!is_string(r.tree, url) || !normalized_url(string_of(r.tree, url))) return lock_invalid_value(r, url);
    r.f.pop();
    entry.rev = string_of(r.tree, rev);
    entry.url = string_of(r.tree, url);
    (void)index;
    if (LockDocumentAccess::repositories(r.lock).push(static_cast<LockRepository&&>(entry)).failed()) {
        return r.f.fault(stxlib::ErrorKind::out_of_memory);
    }
    return true;
}

// Reading step 2.
bool check_lock_schema(LockReader& r) noexcept {
    const JsonRef root = r.tree.root();
    if (!exact_members(r, root, View<MemberName>(lock_root_names), true)) return false;
    if (!hex_member(r, root, "seal")) return false;
    const JsonRef value = *member_of(r.tree, root, "lock").value();
    r.f.push_key("lock");
    if (!exact_members(r, value, View<MemberName>(lock_value_names), false)) return false;
    if (!hex_member(r, value, "declared")) return false;
    const JsonRef format = *member_of(r.tree, value, "format").value();
    r.f.push_key("format");
    if (!is_integer(r.tree, format) || integer_of(r.tree, format) != 1) return lock_invalid_value(r, format);
    r.f.pop();
    const JsonRef repositories = *member_of(r.tree, value, "repositories").value();
    r.f.push_key("repositories");
    if (!is_array(r.tree, repositories)) return lock_invalid_value(r, repositories);
    Optional<JsonRef> element = r.tree.first_child(repositories);
    u32 index = 0;
    TextView previous{};
    while (element.present()) {
        const JsonRef repository = *element.value();
        r.f.push_index(index);
        if (index == lock_repository_limit) return r.f.fail_value(ManifestClass::lock_limit, repository);
        if (!check_repository(r, repository, index)) return false;
        const TextView url = LockDocumentAccess::repositories(r.lock)[index].url;
        if (index > 0 && stxlib::compare_text(previous, url) >= 0) {
            r.f.push_key("url");
            return lock_invalid_value(r, *member_of(r.tree, repository, "url").value());
        }
        previous = url;
        r.f.pop();
        element = r.tree.next_sibling(repository);
        index = index + 1;
    }
    if (r.expectation.stx_build_root) {
        // Exactly one entry, whose url is row 0's (section 4).
        if (index != 1) return lock_invalid_value(r, repositories);
        stxlib::Utf8String row_url{};
        if (normalize_url(r.expectation.row0.url, row_url).failed()) return r.f.fault(stxlib::ErrorKind::out_of_memory);
        if (LockDocumentAccess::repositories(r.lock)[0].url != row_url.view()) {
            r.f.push_index(0);
            r.f.push_key("url");
            return lock_invalid_value(r, *member_of(r.tree, *r.tree.first_child(repositories).value(), "url").value());
        }
    }
    r.f.pop();
    r.f.pop();
    return true;
}

// Reading step 3.
bool check_seal(LockReader& r) noexcept {
    const JsonRef root = r.tree.root();
    stxlib::Utf8String bytes{};
    if (!canonical_bytes(r.tree, *member_of(r.tree, root, "lock").value(), bytes)) {
        return r.f.fault(stxlib::ErrorKind::out_of_memory);
    }
    const JsonRef seal = *member_of(r.tree, root, "seal").value();
    if (!identity_matches(blake3_identity(chars(bytes.view())), string_of(r.tree, seal))) {
        r.f.push_key("seal");
        return r.f.fail_value(ManifestClass::lock_seal, seal);
    }
    return true;
}

// Reading step 4: `declared`, then the repositories against those reached.
bool check_stale(LockReader& r) noexcept {
    const JsonRef value = *member_of(r.tree, r.tree.root(), "lock").value();
    const JsonRef declared = *member_of(r.tree, value, "declared").value();
    if (!identity_matches(r.expectation.declared, string_of(r.tree, declared))) {
        r.f.push_key("lock");
        r.f.push_key("declared");
        return r.f.fail_value(ManifestClass::lock_stale, declared);
    }
    const View<LockRepository> entries = LockDocumentAccess::repositories(r.lock).view();
    const JsonRef repositories = *member_of(r.tree, value, "repositories").value();
    const View<TextView> reached = r.expectation.reached;
    bool same = reached.count() == entries.count();
    for (usize i = 0; same && i < reached.count(); ++i) {
        bool found = false;
        for (usize j = 0; j < entries.count(); ++j) {
            if (entries[j].url == reached[i]) found = true;
        }
        same = found;
    }
    if (!same && !r.expectation.stx_build_root) {
        r.f.push_key("lock");
        r.f.push_key("repositories");
        return r.f.fail_value(ManifestClass::lock_stale, repositories);
    }
    return true;
}

} // namespace

LockRead read_lock_t::operator()(const View<char> bytes, const LockExpectation& expectation) const noexcept {
    LockDocument lock{};
    ManifestFailure failure{};
    Optional<stxlib::ErrorRecord> fault{};
    if (!read_strict(bytes, LockDocumentAccess::tree(lock), failure, fault)) {
        if (fault.present()) return LockRead::from_fault(*fault.value());
        return LockRead::from_failure(failure);
    }
    {
        FailureBuilder failures(bytes, LockDocumentAccess::tree(lock));
        LockReader r{failures, LockDocumentAccess::tree(lock), expectation, lock};
        const bool read = check_lock_schema(r) && check_seal(r) && check_stale(r);
        if (!read) {
            if (failures.faulted()) return LockRead::from_fault(*failures.fault());
            return LockRead::from_failure(failures.failure());
        }
    }
    return LockRead::from_document(static_cast<LockDocument&&>(lock));
}

bool check_fetched_t::operator()(const LockDocument& lock, const TextView url, const TextView rev,
                                 const TextView package, const Identity& manifest,
                                 ManifestFailure& failure) const noexcept {
    const View<LockRepository> entries = lock.repositories();
    const JsonDocument& tree = lock.tree();
    const JsonRef repositories =
        *member_of(tree, *member_of(tree, tree.root(), "lock").value(), "repositories").value();
    for (usize i = 0; i < entries.count(); ++i) {
        if (entries[i].url != url) continue;
        const JsonRef entry = *tree.element(repositories, i).value();
        Keypath keypath{};
        const bool built = keypath.append_key("lock") && keypath.append_key("repositories") &&
                           keypath.append_index(static_cast<u32>(i));
        failure.error_class = ManifestClass::lock_mismatch;
        failure.inner_class = ManifestClass::lock_mismatch;
        if (entries[i].rev != rev) {
            const JsonRef value = *member_of(tree, entry, "rev").value();
            failure.position = JsonPosition{value_position(tree, value).byte_offset, 1,
                                            static_cast<u32>(value_position(tree, value).byte_offset + 1)};
            failure.keypath = keypath;
            const bool named = built && failure.keypath.append_key("rev");
            (void)named;
            return false;
        }
        for (u32 m = 0; m < entries[i].manifest_count; ++m) {
            const LockManifest& recorded = lock.manifests()[entries[i].first_manifest + m];
            if (recorded.package != package) continue;
            if (identity_matches(manifest, recorded.identity)) return true;
            const JsonRef manifests = *member_of(tree, entry, "manifests").value();
            const JsonRef value = *member_of(tree, manifests, package).value();
            failure.position = JsonPosition{value_position(tree, value).byte_offset, 1,
                                            static_cast<u32>(value_position(tree, value).byte_offset + 1)};
            failure.keypath = keypath;
            const bool named = built && failure.keypath.append_key("manifests") && failure.keypath.append_key(package);
            (void)named;
            return false;
        }
        // The lock holds no identity for the package: a stale lock rather
        // than a mismatch of the tree.
        failure.error_class = ManifestClass::lock_stale;
        failure.inner_class = ManifestClass::lock_stale;
        failure.position = JsonPosition{value_position(tree, entry).byte_offset, 1,
                                        static_cast<u32>(value_position(tree, entry).byte_offset + 1)};
        failure.keypath = keypath;
        return false;
    }
    failure.error_class = ManifestClass::lock_stale;
    failure.inner_class = ManifestClass::lock_stale;
    failure.position = JsonPosition{0, 1, 1};
    failure.keypath.clear();
    const bool built = failure.keypath.append_key("lock") && failure.keypath.append_key("repositories");
    (void)built;
    return false;
}

} // namespace mir::boot
