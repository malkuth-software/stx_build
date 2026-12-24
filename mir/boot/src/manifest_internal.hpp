#pragma once

// The manifest module's private contracts, shared by its sources:
// - the four uses of STXlib requests not yet on mir/requests (R17 the
//   surface reader, J2 positions, R16 the member-set check, R18 the
//   canonical writer), each behind one function of manifest_requests.cpp, so
//   that the day the requests land only that file meets their final names;
// - positions with byte columns, keypath building and the first failure;
// - the closed vocabularies of format 1 and the word, name and path rules of
//   MANIFEST.md 3.1, as named predicates;
// - access to the private fields of the public records.

#include "mir/boot/manifest.hpp"

#include "stxlib/inline_vector.hpp"
#include "stxlib/json.hpp"
#include "stxlib/text.hpp"
#include "stxlib/vector.hpp"

namespace mir::boot {

using stxlib::JsonDocument;
using stxlib::JsonKind;
using stxlib::JsonPosition;
using stxlib::JsonRef;
using stxlib::Optional;
using stxlib::TextView;
using stxlib::u32;
using stxlib::u64;
using stxlib::u8;
using stxlib::usize;
using stxlib::View;

// ---------------------------------------------------------------------------
// Requests (manifest_requests.cpp). Nothing else of the module names them.

// The plain tree of R17, or its one failure translated into 1.5's class at
// R17's position (whose column this module replaces by the byte column), or
// a fault for a failure that belongs to no input.
enum class TomlOutcome : u8 {
    tree,
    failure,
    fault,
};

struct TomlRead final {
    TomlOutcome outcome{TomlOutcome::fault};
    JsonDocument tree{};
    ManifestFailure failure{};
    Optional<stxlib::ErrorRecord> fault{};
};

// R17: bytes to the plain tree under 1.4's first table and the version line
// `format = 1` (MANIFEST.md 10.2, S1).
void read_toml(View<char> bytes, TomlRead& read) noexcept;

// J2: the position of a value's first byte, and of a member value's name.
[[nodiscard]] JsonPosition value_position(const JsonDocument& document, JsonRef value) noexcept;
[[nodiscard]] JsonPosition name_position(const JsonDocument& document, JsonRef member_value) noexcept;

// R16 (M1): the member-set check of one object. `names` are the table's
// admitted names in bytewise order, each marked required or not. Writes,
// for each member in document order, the index of its name in `names` or
// member_unknown; and the indices of the absent required names in `names`'
// order. The capacities are the format's: 256 members (1.4), and no table
// of the schema has more than 64 names.
inline constexpr u32 member_unknown = 0xffffffffu;
inline constexpr u32 member_capacity = 256;
inline constexpr u32 name_capacity = 64;

struct MemberName final {
    TextView name{};
    bool required{false};
};

struct MemberMatches final {
    u32 members{0};
    u32 member_names[member_capacity]{};
    u32 absent{0};
    u32 absent_required[name_capacity]{};
};

[[nodiscard]] bool check_members(const JsonDocument& document, JsonRef object, View<MemberName> names,
                                 MemberMatches& matches) noexcept;

// BLAKE3-256 of bytes (FOUNDATION.md's request "new", mir/blake3).
[[nodiscard]] Identity blake3_identity(View<char> bytes) noexcept;

// 2.7 step 1: STXlib's JSON reader under 2.7's limits and options, with
// positions (J2). A failure of the input gives its byte offset.
struct CanonicalJson final {
    TomlOutcome outcome{TomlOutcome::fault};
    JsonDocument document{};
    usize offset{0};
    Optional<stxlib::ErrorRecord> fault{};
};
void read_canonical_json(View<char> bytes, CanonicalJson& read) noexcept;

// R18 (W1): a JsonWriter in canonical mode over `output`, with a byte limit.
// The one place a canonical writer is made.
class CanonicalWriter final {
public:
    CanonicalWriter(stxlib::Utf8String& output, usize byte_limit) noexcept;
    CanonicalWriter(const CanonicalWriter&) = delete;
    CanonicalWriter& operator=(const CanonicalWriter&) = delete;
    [[nodiscard]] stxlib::JsonWriter& writer() & noexcept { return writer_; }

private:
    stxlib::JsonWriter writer_;
};

// ---------------------------------------------------------------------------
// Positions.

// The byte column of `offset` in `bytes`: the offset less the offset of its
// line's start, plus one. The CR of a CR LF lies at the end of its line, so
// it is never counted before the reported byte.
[[nodiscard]] JsonPosition byte_position(View<char> bytes, usize offset) noexcept;
inline constexpr JsonPosition root_position{0, 1, 1};

// ---------------------------------------------------------------------------
// Text.

// A view of text[from, from + count). The caller cuts only at ASCII bytes
// of well-formed text, so the piece is well-formed; an empty view otherwise.
[[nodiscard]] TextView sub_text(TextView text, usize from, usize count) noexcept;
[[nodiscard]] bool starts_with_text(TextView text, TextView prefix) noexcept;
[[nodiscard]] bool ends_with_text(TextView text, TextView suffix) noexcept;
// The text from the last '.' of the last segment, or empty.
[[nodiscard]] TextView extension_of(TextView path) noexcept;
// Whether two texts are equal under ASCII case folding.
[[nodiscard]] bool equal_folded(TextView left, TextView right) noexcept;
// Whether `inner` names `outer` or a path below it ("one inside the other").
[[nodiscard]] bool path_at_or_below(TextView inner, TextView outer) noexcept;
[[nodiscard]] bool path_at_or_below_folded(TextView inner, TextView outer) noexcept;

// The word rules of MANIFEST.md 3.1.
[[nodiscard]] bool is_name(TextView text) noexcept;          // [a-z][a-z0-9_]*, <= 64
[[nodiscard]] bool is_feature_value(TextView text) noexcept; // [a-z0-9][a-z0-9_]*, <= 64
[[nodiscard]] bool is_reference(TextView text) noexcept;     // name or name.name
[[nodiscard]] bool is_environment_key(TextView text) noexcept;
[[nodiscard]] bool is_reserved_environment_key(TextView text) noexcept;
[[nodiscard]] bool is_define(TextView text) noexcept;
[[nodiscard]] bool is_word(TextView text) noexcept;
[[nodiscard]] bool is_url(TextView text) noexcept;
[[nodiscard]] bool is_revision(TextView text) noexcept;
[[nodiscard]] bool is_path(TextView text) noexcept;
[[nodiscard]] bool is_output_name(TextView text) noexcept;
[[nodiscard]] bool is_program_name(TextView text) noexcept;  // [A-Za-z0-9_.+-]+
[[nodiscard]] bool is_epochs_literal(TextView text) noexcept; // decimal 0..255, shortest
// A policy word: a word naming no file, directory or definition (4a).
[[nodiscard]] bool is_policy_word(TextView text) noexcept;

// The reference's qualifier and name; the qualifier is empty when unqualified.
struct ReferenceParts final {
    TextView qualifier{};
    TextView name{};
};
[[nodiscard]] ReferenceParts split_reference(TextView reference) noexcept;

// ---------------------------------------------------------------------------
// Vocabularies of format 1 (3.1), each in vocabulary order.

struct Vocabulary final {
    const TextView* values;
    u32 count;
};

inline constexpr TextView os_values[] = {"linux", "macos", "windows"};
inline constexpr TextView arch_values[] = {"x86_64", "aarch64"};
inline constexpr TextView instrument_values[] = {"none", "address_undefined", "thread", "profile"};
inline constexpr TextView opt_values[] = {"o0", "o1", "o2"};
inline constexpr TextView debug_values[] = {"none", "lines", "full"};
inline constexpr TextView rules_values[] = {"ordinary", "house"};
inline constexpr TextView place_values[] = {"first", "c_library"};
inline constexpr TextView kind_values[] = {"mir-program", "package"}; // policy table's `kind` (4a)
inline constexpr TextView language_values[] = {"cpp", "c", "asm_pp"};
inline constexpr TextView phase_values[] = {"language", "target", "optimization", "instrument"};
inline constexpr TextView role_values[] = {"source", "header", "private", "archive", "exports", "data", "fragment"};

inline constexpr Vocabulary os_vocabulary{os_values, 3};
inline constexpr Vocabulary arch_vocabulary{arch_values, 2};
inline constexpr Vocabulary instrument_vocabulary{instrument_values, 4};
inline constexpr Vocabulary opt_vocabulary{opt_values, 3};
inline constexpr Vocabulary debug_vocabulary{debug_values, 3};
inline constexpr Vocabulary rules_vocabulary{rules_values, 2};
inline constexpr Vocabulary place_vocabulary{place_values, 2};
inline constexpr Vocabulary kind_vocabulary{kind_values, 2};
inline constexpr Vocabulary language_vocabulary{language_values, 3};
inline constexpr Vocabulary phase_vocabulary{phase_values, 4};
inline constexpr Vocabulary role_vocabulary{role_values, 7};

// The value's index in the vocabulary, or member_unknown.
[[nodiscard]] u32 vocabulary_index(const Vocabulary& vocabulary, TextView value) noexcept;

// The role an output's extension gives (3.10).
[[nodiscard]] TextView role_by_extension(TextView name) noexcept;

// ---------------------------------------------------------------------------
// The walk's path and the first failure.

enum class SegmentKind : u8 {
    key,
    index,
};

struct Segment final {
    SegmentKind kind{SegmentKind::key};
    TextView key{};
    u32 index{0};
};

// The current keypath: an explicit stack, deeper than the format's depth of
// 8 by the two segments a failure may name below a value (a key and an
// index), so a push never fails on valid bounds.
inline constexpr usize path_depth = 12;

class FailureBuilder final {
public:
    FailureBuilder(View<char> bytes, const JsonDocument& tree) noexcept : bytes_(bytes), tree_(tree) {}

    [[nodiscard]] bool failed() const noexcept { return failed_; }
    [[nodiscard]] bool faulted() const noexcept { return fault_.present(); }
    [[nodiscard]] const ManifestFailure& failure() const& noexcept { return failure_; }
    [[nodiscard]] const stxlib::ErrorRecord* fault() const& noexcept { return fault_.value(); }

    void push_key(TextView key) noexcept;
    void push_index(u32 index) noexcept;
    void pop() noexcept;

    // Records the failure at a position, with the current path as keypath
    // (none for a syntax class). Returns false, for `return fail(...)`.
    [[nodiscard]] bool fail_at(ManifestClass error_class, JsonPosition position) noexcept;
    [[nodiscard]] bool fail_value(ManifestClass error_class, JsonRef value) noexcept;
    [[nodiscard]] bool fail_name(ManifestClass error_class, JsonRef member_value) noexcept;
    // The current path, then `key`, as the keypath; at the table's position.
    [[nodiscard]] bool fail_missing(JsonRef table, TextView key, bool table_is_root) noexcept;
    // A failure that belongs to no input.
    [[nodiscard]] bool fault(stxlib::ErrorKind kind) noexcept;

    [[nodiscard]] const JsonDocument& tree() const& noexcept { return tree_; }
    [[nodiscard]] View<char> bytes() const noexcept { return bytes_; }

private:
    [[nodiscard]] bool fill_keypath(Keypath& keypath) const noexcept;

    View<char> bytes_;
    const JsonDocument& tree_;
    stxlib::InlineVector<Segment, path_depth> path_{};
    bool failed_{false};
    ManifestFailure failure_{};
    Optional<stxlib::ErrorRecord> fault_{};
};

// ---------------------------------------------------------------------------
// Tree queries used everywhere.

[[nodiscard]] bool is_string(const JsonDocument& tree, JsonRef value) noexcept;
[[nodiscard]] TextView string_of(const JsonDocument& tree, JsonRef value) noexcept;
[[nodiscard]] bool is_boolean(const JsonDocument& tree, JsonRef value) noexcept;
[[nodiscard]] bool boolean_of(const JsonDocument& tree, JsonRef value) noexcept;
[[nodiscard]] bool is_integer(const JsonDocument& tree, JsonRef value) noexcept;
[[nodiscard]] u64 integer_of(const JsonDocument& tree, JsonRef value) noexcept;
[[nodiscard]] bool is_object(const JsonDocument& tree, JsonRef value) noexcept;
[[nodiscard]] bool is_array(const JsonDocument& tree, JsonRef value) noexcept;
// The member value named `name`, or none.
[[nodiscard]] Optional<JsonRef> member_of(const JsonDocument& tree, JsonRef object, TextView name) noexcept;

// ---------------------------------------------------------------------------
// Private access to the public records.

struct ManifestDocumentAccess final {
    static void set_kind(ManifestDocument& document, ManifestKind kind) noexcept { document.kind_ = kind; }
    static stxlib::Utf8String& canonical(ManifestDocument& document) noexcept { return document.canonical_; }
    static JsonDocument& canonical_tree(ManifestDocument& document) noexcept { return document.canonical_tree_; }
    static JsonDocument& plain_tree(ManifestDocument& document) noexcept { return document.plain_tree_; }
};

struct PolicyTableAccess final {
    static stxlib::Utf8String& canonical(PolicyTable& table) noexcept { return table.canonical_; }
    static JsonDocument& canonical_tree(PolicyTable& table) noexcept { return table.canonical_tree_; }
    static stxlib::Vector<PolicyRow>& rows(PolicyTable& table) noexcept { return table.rows_; }
    static stxlib::Vector<TextView>& words(PolicyTable& table) noexcept { return table.words_; }
};

struct LockDocumentAccess final {
    static JsonDocument& tree(LockDocument& lock) noexcept { return lock.tree_; }
    static stxlib::Vector<LockRepository>& repositories(LockDocument& lock) noexcept { return lock.repositories_; }
    static stxlib::Vector<LockManifest>& manifests(LockDocument& lock) noexcept { return lock.manifests_; }
};

struct ProgramModelAccess final {
    static JsonDocument& canonical_tree(ProgramModel& model) noexcept { return model.canonical_tree_; }
    static void set_program(ProgramModel& model, TextView program) noexcept { model.program_ = program; }
    static stxlib::Vector<ModelBlock>& blocks(ProgramModel& model) noexcept { return model.blocks_; }
    static stxlib::Vector<ModelRecord>& records(ProgramModel& model) noexcept { return model.records_; }
    static stxlib::Vector<ModelStep>& steps(ProgramModel& model) noexcept { return model.steps_; }
    static stxlib::Vector<TextView>& step_words(ProgramModel& model) noexcept { return model.step_words_; }
};

// ---------------------------------------------------------------------------
// Between the module's sources.

// manifest_schema.cpp: P0 and P1 over a plain tree. True when every check
// passed; otherwise the builder holds the failure or the fault. `kind` is
// set when the checks pass.
[[nodiscard]] bool check_manifest_schema(FailureBuilder& failures, ManifestKind& kind) noexcept;

// manifest_normalize.cpp: N1 to N4 over a plain tree that passed the
// schema layer. True on success; otherwise canonical-too-large or a fault
// is in the builder.
[[nodiscard]] bool normalize_manifest(FailureBuilder& failures, ManifestKind kind,
                                      stxlib::Utf8String& canonical) noexcept;

// manifest_schema.cpp: P0 of the package schema over a fragment (6.2).
[[nodiscard]] bool check_fragment_schema(FailureBuilder& failures) noexcept;

// manifest_policy.cpp: section 4a's schema, then its canonical form.
[[nodiscard]] bool check_policy_schema(FailureBuilder& failures) noexcept;
[[nodiscard]] bool normalize_policy(FailureBuilder& failures, stxlib::Utf8String& canonical) noexcept;

// Reads canonical bytes back into a JsonDocument (the module's own output,
// so a failure is a defect).
[[nodiscard]] bool read_canonical_back(TextView canonical, JsonDocument& document) noexcept;

// The fault record of the module, with operation mir.manifest.read.
[[nodiscard]] stxlib::ErrorRecord manifest_fault(stxlib::ErrorKind kind) noexcept;

} // namespace mir::boot
