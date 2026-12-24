#pragma once

// MIR.Boot `manifest`: the one reader of MIR's build descriptions
// (planning/MANIFEST.md, format 1), on STXlib.
//
// read_manifest turns a mir.toml's bytes into its canonical JSON document or
// into exactly one failure (MANIFEST.md 1.5): the syntax layer is STXlib's
// surface reader (request R17, with positions, J2), the schema layer (3.14,
// P0 and P1) and normalization (2.5, N1 to N4) are this module's. The reader
// is a pure function of the bytes: it opens no file and lists no directory;
// layer 3 (3.15) is the engine's.
//
// read_policy_table reads mir/boot/policy.toml under section 4a's schema.
// read_program_model reads a canonical `mir-program` document into the model
// of MANIFEST.md 3.12 (blocks, records in their fixed order, generate steps).
// convert_line_manifest writes the mir.toml section 9 makes of a line-syntax
// mir.manifest; verify_conversion is section 9's step 11.
//
// Failures are data. A failure that belongs to the input is a ManifestFailure
// (class, position, keypath); a failure that belongs to no input (an
// allocation refused, a defect) is an STXlib ErrorRecord of operation
// mir.manifest.read, out_of_memory or internal_failure (1.5, "Record form").
// No result holds both a document and a failure.
//
// Storage: every block comes from STXlib's allocator through STXlib's
// containers. Nothing recurses over data: every walk runs over an explicit
// stack bounded by the format's depth of 8 (FOUNDATION.md, ruling 2).

#include "stxlib/error.hpp"
#include "stxlib/json.hpp"
#include "stxlib/optional.hpp"
#include "stxlib/result.hpp"
#include "stxlib/text.hpp"
#include "stxlib/text_view.hpp"
#include "stxlib/types.hpp"
#include "stxlib/vector.hpp"
#include "stxlib/view.hpp"

namespace mir::boot {

// ---------------------------------------------------------------------------
// Classes: every error class of MANIFEST.md 1.5 and 3.14 that the reader
// reports, in the order of the specification's tables. The names are the
// classes' spellings (manifest_class_name).

enum class ManifestClass : stxlib::u8 {
    // syntax (1.5)
    too_large,
    byte_order_mark,
    line_too_long,
    bad_utf8,
    bad_byte,
    missing_format,
    bad_format,
    unsupported_format,
    root_key,
    expected_key,
    quoted_key,
    bad_key,
    dotted_key,
    dotted_header,
    expected_bracket,
    expected_equals,
    duplicate_key,
    duplicate_table,
    expected_value,
    unsupported_string,
    bad_escape,
    unterminated_string,
    string_too_long,
    bad_number,
    nested_array,
    expected_separator,
    newline_in_inline_table,
    trailing_comma,
    trailing_content,
    depth_limit,
    count_limit,
    unexpected_end,
    // schema (3.14)
    unknown_section,
    unknown_key,
    mir_program_forbids,
    wrong_type,
    missing_key,
    conflicting_keys,
    bad_name,
    reserved_name,
    bad_path,
    bad_extension,
    bad_value,
    bad_condition,
    duplicate_value,
    link_without_os,
    header_outside_interface,
    source_in_include,
    bad_epochs_step,
    empty_target,
    // reference (3.14)
    duplicate_name,
    unknown_reference,
    declared_later,
    wrong_kind,
    self_reference,
    duplicate_reference,
    qualified_own_package,
    unknown_feature,
    unknown_dependency,
    unknown_step,
    step_owned_twice,
    unowned_output,
    duplicate_output,
    include_name_collision,
    duplicate_path,
    path_case_collision,
    // limit (2.5)
    canonical_too_large,
    // canonical documents (2.7) and their consumers (3.11, 4, 6.2)
    not_canonical,
    lock_invalid,
    lock_limit,
    lock_seal,
    lock_stale,
    lock_mismatch,
    revision_unreachable,
    fragment_invalid,
    distillate_invalid,
};

struct manifest_class_name_t final {
    [[nodiscard]] stxlib::TextView operator()(ManifestClass error_class) const noexcept;
};
inline constexpr manifest_class_name_t manifest_class_name{};

// Whether the class is one of 1.5's syntax classes (its line has no keypath).
struct is_syntax_class_t final {
    [[nodiscard]] bool operator()(ManifestClass error_class) const noexcept;
};
inline constexpr is_syntax_class_t is_syntax_class{};

// ---------------------------------------------------------------------------
// The keypath of a schema or reference failure, written as 3.14 writes it:
// `target[3].sources[5].when.os`, `dependencies.gui_forms.git`, indices from
// 0. Its length is bounded by the format: at most 8 levels, each a key of at
// most 64 bytes or an index below 65,536, so 640 bytes always suffice.

inline constexpr stxlib::usize keypath_capacity = 640;

class Keypath final {
public:
    Keypath() noexcept = default;

    [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
    [[nodiscard]] stxlib::usize count() const noexcept { return count_; }
    // The keypath's text, borrowed from this record.
    [[nodiscard]] stxlib::TextView view() const& noexcept;
    stxlib::TextView view() const&& = delete;

    // Appends `.key` (or `key` first). False, and nothing appended, when the
    // capacity would be exceeded, which the format's bounds rule out.
    [[nodiscard]] bool append_key(stxlib::TextView key) noexcept;
    // Appends `[index]`.
    [[nodiscard]] bool append_index(stxlib::u32 index) noexcept;
    void clear() noexcept { count_ = 0; }

private:
    char bytes_[keypath_capacity]{};
    stxlib::u32 count_{0};
};

// One failure that belongs to the input. For fragment-invalid,
// `inner_class` is the class the package schema found inside the fragment
// (6.2); for every other class it equals `error_class`. `position.byte_offset` is the byte
// offset of the reported byte, `position.line` its line from 1 and
// `position.column` its byte column from 1 (the CR of a CR LF is not a
// column), computed by this module from the offset and the bytes
// (FOUNDATION.md ruling 25: J3 is not requested). `too-large` is at 0:0.
// `keypath` is empty for a syntax class and for canonical-too-large.
struct ManifestFailure final {
    ManifestClass error_class{ManifestClass::bad_value};
    ManifestClass inner_class{ManifestClass::bad_value};
    stxlib::JsonPosition position{};
    Keypath keypath{};
};

// What a failure's ErrorRecord says it was reading (1.5, "Record form").
enum class ManifestSubject : stxlib::u8 {
    manifest,  // operation mir.manifest.read
    canonical, // operation mir.canonical.read: a lock, a fragment, a distillate
};

// The ErrorRecord of a failure: limit_exceeded for the limit classes,
// unsupported for unsupported-format, invalid_argument for every other
// class; code the byte offset; message the class name.
struct manifest_failure_record_t final {
    [[nodiscard]] stxlib::ErrorRecord operator()(const ManifestFailure& failure,
                                                 ManifestSubject subject) const noexcept;
};
inline constexpr manifest_failure_record_t manifest_failure_record{};

// Writes the failure's one line into `line` (replacing its contents, no LF):
// `<file>:<line>:<column>: <class>` for a syntax class and
// canonical-too-large, `<file>:<line>:<column>: <class>: <keypath>`
// otherwise. `file` is the caller's name, relative to the source root.
struct render_manifest_failure_t final {
    [[nodiscard]] stxlib::OperationStatus operator()(stxlib::TextView file, const ManifestFailure& failure,
                                                     stxlib::Utf8String& line) const noexcept;
};
inline constexpr render_manifest_failure_t render_manifest_failure{};

// ---------------------------------------------------------------------------
// The read.

enum class ManifestKind : stxlib::u8 {
    package,     // [package] of kind "package"
    mir_program, // [package] of kind "mir-program"
    workspace,   // [workspace]
};

// A read manifest: its canonical bytes (2.3), the canonical document read
// back as a JsonDocument for consumers, and the plain tree the bytes were
// read into, kept for its positions (3.15: layer 3 reports at them).
class ManifestDocument final {
public:
    ManifestDocument() noexcept = default;
    ManifestDocument(ManifestDocument&& other) noexcept = default;
    ManifestDocument& operator=(ManifestDocument&& other) noexcept = default;
    ManifestDocument(const ManifestDocument&) = delete;
    ManifestDocument& operator=(const ManifestDocument&) = delete;
    ~ManifestDocument() = default;

    [[nodiscard]] ManifestKind kind() const noexcept { return kind_; }
    // The canonical bytes: no whitespace, keys bytewise, no final LF.
    [[nodiscard]] stxlib::TextView canonical() const& noexcept { return canonical_.view(); }
    stxlib::TextView canonical() const&& = delete;
    [[nodiscard]] const stxlib::JsonDocument& canonical_tree() const& noexcept { return canonical_tree_; }
    const stxlib::JsonDocument& canonical_tree() const&& = delete;
    [[nodiscard]] const stxlib::JsonDocument& plain_tree() const& noexcept { return plain_tree_; }
    const stxlib::JsonDocument& plain_tree() const&& = delete;

private:
    friend struct ManifestDocumentAccess;
    ManifestKind kind_{ManifestKind::package};
    stxlib::Utf8String canonical_{};
    stxlib::JsonDocument canonical_tree_{};
    stxlib::JsonDocument plain_tree_{};
};

enum class ReadOutcome : stxlib::u8 {
    document, // the whole canonical document
    failure,  // one failure of the input
    fault,    // no input's fault: out_of_memory or internal_failure
};

// The result of a read: exactly one of a document, a failure and a fault,
// in the manner of JsonReadResult (which also holds an empty document beside
// a failure). Made only by the three factories; read only by the queries.
template <typename Document, typename Failure>
class ReadResult final {
public:
    [[nodiscard]] static ReadResult from_document(Document&& document) noexcept {
        ReadResult result(ReadOutcome::document);
        result.document_ = static_cast<Document&&>(document);
        return result;
    }
    [[nodiscard]] static ReadResult from_failure(const Failure& failure) noexcept {
        ReadResult result(ReadOutcome::failure);
        result.failure_ = failure;
        return result;
    }
    [[nodiscard]] static ReadResult from_fault(const stxlib::ErrorRecord& record) noexcept {
        ReadResult result(ReadOutcome::fault);
        result.fault_ = stxlib::Optional<stxlib::ErrorRecord>::of(record);
        return result;
    }
    ReadResult(ReadResult&&) noexcept = default;
    ReadResult& operator=(ReadResult&&) noexcept = default;
    ReadResult(const ReadResult&) = delete;
    ReadResult& operator=(const ReadResult&) = delete;
    ~ReadResult() = default;

    [[nodiscard]] ReadOutcome outcome() const noexcept { return outcome_; }
    [[nodiscard]] const Document* document() const& noexcept {
        if (outcome_ != ReadOutcome::document) return nullptr;
        return &document_;
    }
    [[nodiscard]] Document* document() & noexcept {
        if (outcome_ != ReadOutcome::document) return nullptr;
        return &document_;
    }
    Document* document() && = delete;
    [[nodiscard]] const Failure* failure() const& noexcept {
        if (outcome_ != ReadOutcome::failure) return nullptr;
        return &failure_;
    }
    const Failure* failure() && = delete;
    [[nodiscard]] const stxlib::ErrorRecord* fault() const& noexcept {
        if (outcome_ != ReadOutcome::fault) return nullptr;
        return fault_.value();
    }
    const stxlib::ErrorRecord* fault() && = delete;

private:
    explicit ReadResult(const ReadOutcome outcome) noexcept : outcome_(outcome) {}
    ReadOutcome outcome_;
    Document document_{};
    Failure failure_{};
    stxlib::Optional<stxlib::ErrorRecord> fault_{};
};

using ManifestRead = ReadResult<ManifestDocument, ManifestFailure>;

// Bounds of the reader (MANIFEST.md 1.4).
inline constexpr stxlib::usize manifest_input_limit = 1048576;
inline constexpr stxlib::usize canonical_output_limit = 16777216;

// The whole reader: R17's surface reader into the plain tree, then the
// schema layer and normalization. `bytes` are the file's bytes, at most
// manifest_input_limit of them (more is too-large at 0:0).
struct read_manifest_t final {
    [[nodiscard]] ManifestRead operator()(stxlib::View<char> bytes) const noexcept;
};
inline constexpr read_manifest_t read_manifest{};

// The schema layer and normalization over a plain tree R17 has already read
// from `bytes`; the bytes give byte columns. The document takes the tree.
struct read_manifest_tree_t final {
    [[nodiscard]] ManifestRead operator()(stxlib::JsonDocument&& plain_tree,
                                          stxlib::View<char> bytes) const noexcept;
};
inline constexpr read_manifest_tree_t read_manifest_tree{};

// Writes a plain tree in the serialization of 2.3 with every object's
// members in bytewise order of their names (the form of the conformance
// corpus's `.plain.json`, and the oracle comparison of 1.6). Replaces the
// contents of `output`.
struct write_plain_tree_t final {
    [[nodiscard]] stxlib::OperationStatus operator()(const stxlib::JsonDocument& plain_tree,
                                                     stxlib::Utf8String& output) const noexcept;
};
inline constexpr write_plain_tree_t write_plain_tree{};

// ---------------------------------------------------------------------------
// The policy table, mir/boot/policy.toml (MANIFEST.md 4a).

enum class PolicyPhase : stxlib::u8 {
    language,
    target,
    optimization,
    instrument,
};

// One slot of a row's `when`, as a mask over the slot's vocabulary in
// vocabulary order: bit v set when the row admits value v. An absent slot
// admits every value (all bits of the vocabulary set).
enum class PolicySlot : stxlib::u8 {
    kind,       // mir-program, package
    rules,      // ordinary, house
    exceptions, // true, false
    instrument, // none, address_undefined, thread, profile
    opt,        // o0, o1, o2
    debug,      // none, lines, full
    language,   // cpp, c, asm_pp
    os,         // linux, macos, windows
    arch,       // x86_64, aarch64
};
inline constexpr stxlib::u32 policy_slot_count = 9;

struct PolicyRow final {
    PolicyPhase phase{PolicyPhase::language};
    stxlib::u8 admits[policy_slot_count]{};
    stxlib::u32 first_word{0}; // into PolicyTable::words()
    stxlib::u32 word_count{0};
};

// A read policy table: its canonical bytes, its rows in file order, and the
// rows' words, borrowed from the canonical document this record holds.
class PolicyTable final {
public:
    PolicyTable() noexcept = default;
    PolicyTable(PolicyTable&& other) noexcept = default;
    PolicyTable& operator=(PolicyTable&& other) noexcept = default;
    PolicyTable(const PolicyTable&) = delete;
    PolicyTable& operator=(const PolicyTable&) = delete;
    ~PolicyTable() = default;

    [[nodiscard]] stxlib::TextView canonical() const& noexcept { return canonical_.view(); }
    stxlib::TextView canonical() const&& = delete;
    [[nodiscard]] stxlib::View<PolicyRow> rows() const& noexcept { return rows_.view(); }
    stxlib::View<PolicyRow> rows() const&& = delete;
    [[nodiscard]] stxlib::View<stxlib::TextView> words() const& noexcept { return words_.view(); }
    stxlib::View<stxlib::TextView> words() const&& = delete;

private:
    friend struct PolicyTableAccess;
    stxlib::Utf8String canonical_{};
    stxlib::JsonDocument canonical_tree_{};
    stxlib::Vector<PolicyRow> rows_{};
    stxlib::Vector<stxlib::TextView> words_{};
};

using PolicyRead = ReadResult<PolicyTable, ManifestFailure>;

struct read_policy_table_t final {
    [[nodiscard]] PolicyRead operator()(stxlib::View<char> bytes) const noexcept;
};
inline constexpr read_policy_table_t read_policy_table{};

// ---------------------------------------------------------------------------
// The mir-program model (MANIFEST.md 3.12; mir/boot/MANIFEST.md section 2).

enum class BlockKind : stxlib::u8 {
    module,
    test,
    tool,
};

// The record kinds, numbered as mir/boot/MANIFEST.md 3.7 digests them.
enum class RecordKind : stxlib::u8 {
    header = 0,
    source = 1,
    link = 2,
    link_word = 3,
    parent = 4,
    uses = 5,
    data = 6,
    generate = 7,
};

enum class ModelOs : stxlib::u8 {
    any = 0,
    os_linux = 1,
    os_macos = 2,
    os_windows = 3,
};

enum class ModelArch : stxlib::u8 {
    any = 0,
    arch_x86_64 = 1,
    arch_aarch64 = 2,
};

// One record. `text` is the path, the word, or the whole reference; for a
// reference, `qualifier` is its program (or `stxlib`), empty for a block of
// the same program, and `name` the block. For a generate record, `step`
// indexes ProgramModel::steps() and the texts are empty.
struct ModelRecord final {
    RecordKind kind{RecordKind::header};
    ModelOs os{ModelOs::any};
    ModelArch arch{ModelArch::any};
    stxlib::TextView text{};
    stxlib::TextView qualifier{};
    stxlib::TextView name{};
    stxlib::u32 step{0};
};

// A generate step: its tool reference, and its literals, inputs and outputs
// as runs of ProgramModel::step_words().
struct ModelStep final {
    stxlib::TextView tool{};
    stxlib::u32 first_literal{0};
    stxlib::u32 literal_count{0};
    stxlib::u32 first_input{0};
    stxlib::u32 input_count{0};
    stxlib::u32 first_output{0};
    stxlib::u32 output_count{0};
};

struct ModelBlock final {
    BlockKind kind{BlockKind::module};
    stxlib::TextView name{};
    stxlib::u32 first_record{0};
    stxlib::u32 record_count{0};
};

class ProgramModel final {
public:
    ProgramModel() noexcept = default;
    ProgramModel(ProgramModel&& other) noexcept = default;
    ProgramModel& operator=(ProgramModel&& other) noexcept = default;
    ProgramModel(const ProgramModel&) = delete;
    ProgramModel& operator=(const ProgramModel&) = delete;
    ~ProgramModel() = default;

    [[nodiscard]] stxlib::TextView program() const& noexcept { return program_; }
    stxlib::TextView program() const&& = delete;
    [[nodiscard]] stxlib::View<ModelBlock> blocks() const& noexcept { return blocks_.view(); }
    stxlib::View<ModelBlock> blocks() const&& = delete;
    [[nodiscard]] stxlib::View<ModelRecord> records() const& noexcept { return records_.view(); }
    stxlib::View<ModelRecord> records() const&& = delete;
    [[nodiscard]] stxlib::View<ModelStep> steps() const& noexcept { return steps_.view(); }
    stxlib::View<ModelStep> steps() const&& = delete;
    [[nodiscard]] stxlib::View<stxlib::TextView> step_words() const& noexcept { return step_words_.view(); }
    stxlib::View<stxlib::TextView> step_words() const&& = delete;

private:
    friend struct ProgramModelAccess;
    stxlib::JsonDocument canonical_tree_{};
    stxlib::TextView program_{};
    stxlib::Vector<ModelBlock> blocks_{};
    stxlib::Vector<ModelRecord> records_{};
    stxlib::Vector<ModelStep> steps_{};
    stxlib::Vector<stxlib::TextView> step_words_{};
};

// Reads the canonical bytes of a mir-program manifest (as read_manifest
// gives them) into the model. A document that is not of kind mir-program,
// or whose canonical form breaks 3.12, is invalid_argument; a block over
// 4,096 records is limit_exceeded (mir/boot/MANIFEST.md 2.7).
struct read_program_model_t final {
    [[nodiscard]] stxlib::OperationResult<ProgramModel> operator()(stxlib::TextView canonical) const noexcept;
};
inline constexpr read_program_model_t read_program_model{};

// ---------------------------------------------------------------------------
// Conversion from the line syntax (MANIFEST.md section 9).

enum class ConversionStop : stxlib::u8 {
    not_line_syntax,     // the input is not a valid line-syntax manifest at `line`
    hand_repair_path,    // step 10: a path 3.1's path rule refuses
    hand_repair_step,    // step 8: a step name equals an existing block name
    too_large,           // the input exceeds 1 MiB
};

struct ConversionFailure final {
    ConversionStop stop{ConversionStop::not_line_syntax};
    stxlib::u32 line{0}; // from 1; 0 for too_large
};

using ConversionRead = ReadResult<stxlib::Utf8String, ConversionFailure>;

// The LF-terminated mir.toml of section 9, steps 1 to 10, or the stop.
struct convert_line_manifest_t final {
    [[nodiscard]] ConversionRead operator()(stxlib::View<char> line_manifest) const noexcept;
};
inline constexpr convert_line_manifest_t convert_line_manifest{};

// Section 9, step 11: the converted bytes read with the reader, their model
// compared record for record with the line syntax's.
enum class VerificationOutcome : stxlib::u8 {
    equal,          // models equal and no block's records were reordered
    epochs_move,    // models equal after grouping; `blocks` lists the blocks whose records were reordered
    models_differ,  // a converter fault: `blocks` holds the first differing block
    unreadable,     // the reader refused the converted bytes, or the input is not line syntax
};

struct Verification final {
    VerificationOutcome outcome{VerificationOutcome::unreadable};
    stxlib::Vector<stxlib::u32> blocks{};
};

struct verify_conversion_t final {
    [[nodiscard]] stxlib::OperationResult<Verification> operator()(stxlib::View<char> line_manifest,
                                                                   stxlib::View<char> converted) const noexcept;
};
inline constexpr verify_conversion_t verify_conversion{};

// ---------------------------------------------------------------------------
// Identities (MANIFEST.md 2.6): BLAKE3-256, written as 64 lower-case hex
// digits.

inline constexpr stxlib::usize identity_bytes = 32;

struct Identity final {
    stxlib::u8 bytes[identity_bytes]{};
};

struct identity_equal_t final {
    [[nodiscard]] bool operator()(const Identity& left, const Identity& right) const noexcept;
};
inline constexpr identity_equal_t identity_equal{};

// Appends the 64 lower-case hex digits of the identity to `text`.
struct append_identity_hex_t final {
    [[nodiscard]] stxlib::OperationStatus operator()(const Identity& identity, stxlib::Utf8String& text) const noexcept;
};
inline constexpr append_identity_hex_t append_identity_hex{};

// The manifest identity: BLAKE3-256 of the canonical bytes.
struct manifest_identity_t final {
    [[nodiscard]] Identity operator()(const ManifestDocument& document) const noexcept;
};
inline constexpr manifest_identity_t manifest_identity{};

// The target identities of a package: BLAKE3-256 of the canonical bytes of
// each element of `target`, in array order, into `identities` (replaced).
// A mir-program document gives them too, though only packages key on them.
struct target_identities_t final {
    [[nodiscard]] stxlib::OperationStatus operator()(const ManifestDocument& document,
                                                     stxlib::Vector<Identity>& identities) const noexcept;
};
inline constexpr target_identities_t target_identities{};

// The policy identity: BLAKE3-256 of the canonical bytes of policy.toml.
struct policy_identity_t final {
    [[nodiscard]] Identity operator()(const PolicyTable& table) const noexcept;
};
inline constexpr policy_identity_t policy_identity{};

// ---------------------------------------------------------------------------
// The canonical-JSON parser (2.7): STXlib's JSON reader, then the value
// model, then the form. A failure is not-canonical at its byte offset, with
// position 1:<offset + 1> and no keypath.

using CanonicalRead = ReadResult<stxlib::JsonDocument, ManifestFailure>;

struct read_canonical_t final {
    [[nodiscard]] CanonicalRead operator()(stxlib::View<char> bytes) const noexcept;
};
inline constexpr read_canonical_t read_canonical{};

// ---------------------------------------------------------------------------
// The lock, mir-lock.json (section 4).

// Row 0 of the program table: STXlib's repository URL and branch (3.12).
struct ProgramTableRow0 final {
    stxlib::TextView url{};
    stxlib::TextView branch{};
};

// The `declared` identity of MIR's programs: BLAKE3-256 of the canonical
// array holding the one `dependencies` object of row 0's implicit
// declaration, as though one manifest declared it,
// [{"stxlib":{"branch":<branch>,"features":{},"git":<normalized url>,"package":"stxlib"}}].
struct implicit_declared_t final {
    [[nodiscard]] stxlib::OperationResult<Identity> operator()(const ProgramTableRow0& row) const noexcept;
};
inline constexpr implicit_declared_t implicit_declared{};

// The `declared` identity of packages: BLAKE3-256 of the canonical array of
// the normalized `dependencies` objects of the root manifest, then of each
// member, in member order.
struct package_declared_t final {
    [[nodiscard]] stxlib::OperationResult<Identity> operator()(
        stxlib::View<const ManifestDocument*> manifests) const noexcept;
};
inline constexpr package_declared_t package_declared{};

// A URL as 3.5 normalizes it: scheme and host lower-cased, then one
// trailing `/` and one trailing `.git` removed. Replaces `normalized`.
struct normalize_url_t final {
    [[nodiscard]] stxlib::OperationStatus operator()(stxlib::TextView url, stxlib::Utf8String& normalized) const noexcept;
};
inline constexpr normalize_url_t normalize_url{};

enum class Requested : stxlib::u8 {
    branch,
    tag,
    rev,
};

struct LockManifest final {
    stxlib::TextView package{};
    stxlib::TextView identity{}; // 64 hex digits
};

struct LockRepository final {
    stxlib::TextView url{};
    stxlib::TextView rev{};
    Requested requested_kind{Requested::branch};
    stxlib::TextView requested{};
    stxlib::u32 first_manifest{0};
    stxlib::u32 manifest_count{0};
};

// What a reading compares the lock with (reading steps 2 and 4): the
// current `declared` identity, and the URLs of every repository the walk
// reached; at the root of stx_build, row 0 (the one entry's URL).
struct LockExpectation final {
    Identity declared{};
    stxlib::View<stxlib::TextView> reached{}; // normalized URLs
    bool stx_build_root{false};
    ProgramTableRow0 row0{};
};

class LockDocument final {
public:
    LockDocument() noexcept = default;
    LockDocument(LockDocument&& other) noexcept = default;
    LockDocument& operator=(LockDocument&& other) noexcept = default;
    LockDocument(const LockDocument&) = delete;
    LockDocument& operator=(const LockDocument&) = delete;
    ~LockDocument() = default;

    [[nodiscard]] stxlib::View<LockRepository> repositories() const& noexcept { return repositories_.view(); }
    stxlib::View<LockRepository> repositories() const&& = delete;
    [[nodiscard]] stxlib::View<LockManifest> manifests() const& noexcept { return manifests_.view(); }
    stxlib::View<LockManifest> manifests() const&& = delete;
    [[nodiscard]] const stxlib::JsonDocument& tree() const& noexcept { return tree_; }
    const stxlib::JsonDocument& tree() const&& = delete;

private:
    friend struct LockDocumentAccess;
    stxlib::JsonDocument tree_{};
    stxlib::Vector<LockRepository> repositories_{};
    stxlib::Vector<LockManifest> manifests_{};
};

using LockRead = ReadResult<LockDocument, ManifestFailure>;

// Reading steps 1 to 4: not-canonical; the schema (lock-invalid, and
// lock-limit past 1,024 repositories); the seal (lock-seal); `declared` and
// the reached repositories (lock-stale). Nothing of the lock is given
// before all four pass. Failures render as `mir-lock.json:...`.
struct read_lock_t final {
    [[nodiscard]] LockRead operator()(stxlib::View<char> bytes, const LockExpectation& expectation) const noexcept;
};
inline constexpr read_lock_t read_lock{};

// Reading step 5, after a fetch by `rev`: the fetched tree's revision and
// the identity of the package's manifest read from it must equal the
// lock's entry for `url`; otherwise lock-mismatch, at the entry's `rev` or
// its `manifests` value. True when they match.
struct check_fetched_t final {
    [[nodiscard]] bool operator()(const LockDocument& lock, stxlib::TextView url, stxlib::TextView rev,
                                  stxlib::TextView package, const Identity& manifest,
                                  ManifestFailure& failure) const noexcept;
};
inline constexpr check_fetched_t check_fetched{};

// `seedbuild lock --stxlib <revision>`'s writer: the canonical bytes of the
// lock of MIR's programs, from row 0, the revision (40 or 64 lower-case hex
// digits; invalid_argument otherwise), the name of STXlib's package and the
// identity of its manifest at that revision. Replaces `lock`. The
// revision's reachability from row 0's branch, the mirror and the file are
// seedbuild's.
struct write_stxlib_lock_t final {
    [[nodiscard]] stxlib::OperationStatus operator()(const ProgramTableRow0& row, stxlib::TextView revision,
                                                     stxlib::TextView package, const Identity& manifest,
                                                     stxlib::Utf8String& lock) const noexcept;
};
inline constexpr write_stxlib_lock_t write_stxlib_lock{};

// ---------------------------------------------------------------------------
// Fragments (6.2) and export distillates (3.11).

// A fragment: the strict parser (not-canonical), then the package schema's
// P0 over the fragment's members (data, format, sources, target), whose
// library admits no system_headers or internal_headers. A schema failure is
// fragment-invalid with the class found as inner_class.
struct read_fragment_t final {
    [[nodiscard]] CanonicalRead operator()(stxlib::View<char> bytes) const noexcept;
};
inline constexpr read_fragment_t read_fragment{};

// `fragment-invalid: <step>/<output>:1:<column>: <class>: <keypath>`.
struct render_fragment_failure_t final {
    [[nodiscard]] stxlib::OperationStatus operator()(stxlib::TextView step, stxlib::TextView output,
                                                     const ManifestFailure& failure,
                                                     stxlib::Utf8String& line) const noexcept;
};
inline constexpr render_fragment_failure_t render_fragment_failure{};

// A distillate: the strict parser. Its schema (3.11, distillate-invalid) is
// open (MANIFEST.md 13, item 9) and is not checked.
struct read_distillate_t final {
    [[nodiscard]] CanonicalRead operator()(stxlib::View<char> bytes) const noexcept;
};
inline constexpr read_distillate_t read_distillate{};

} // namespace mir::boot
