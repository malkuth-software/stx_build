// The schema layer (MANIFEST.md 3.14): P0, the local checks, in the order
// of its table, then P1, the package-wide checks. The first error wins and
// ends the walk.
//
// Bounded work. check_table and check_value call each other along the
// schema's rule graph, never along the data: a rule names the rules of its
// children, and that graph is acyclic (a table's rules reach lists, a list's
// entries reach entry tables, an entry table reaches `when`, `when` reaches
// scalars), so the deepest chain is target, list, entry, when, features,
// value, six frames whatever the input. The current keypath is the explicit
// stack of FailureBuilder (an InlineVector of 12 segments, the format's depth
// of 8 plus a failure's own two). P1's name spaces are HashTextIndex tables
// and Vectors filled in array order, all on STXlib's allocator.

#include "manifest_internal.hpp"

#include "stxlib/ascii.hpp"
#include "stxlib/hash_map.hpp"
#include "stxlib/search.hpp"

namespace mir::boot {

namespace {

// ---------------------------------------------------------------------------
// Key tables. Each lists the names format 1 admits in one table, in
// bytewise order (the order C5 reports absent names in), each marked with
// the manifest kinds that admit it and whether it is required.

constexpr u8 in_package = 1;
constexpr u8 in_program = 2;
constexpr u8 in_both = 3;

enum class Rule : u8 {
    none, // checked elsewhere (a target's kind, package.kind)
    name,
    boolean,
    rules,
    place,
    library_type,
    opt,
    debug,
    instrument,
    profile_name,
    url,
    plain_string,
    revision,
    program_name,
    directory,
    abi_version,
    timeout,
    reference,
    tool_reference,
    role,
    output_name,
    environment,
    sources,
    headers,
    internal_headers,
    system_files,
    data,
    link,
    inputs,
    install_files,
    exports,
    uses,
    defines,
    link_words,
    step_args,
    run_args,
    step_word,
    run_word,
    outputs,
    labels,
    runs,
    members,
    feature_values,
    feature_default,
    when,
    system_headers,
    own_features,
    profile_dependencies,
    entry_path,
    entry_tree,
    entry_step,
    entry_output,
    entry_system,
    entry_ref,
    entry_define,
    entry_word,
};

struct KeySpec final {
    TextView name;
    u8 admits;
    bool required;
    Rule rule;
};

constexpr KeySpec package_keys[] = {
    {"exceptions", in_package, false, Rule::boolean},
    {"kind", in_both, false, Rule::none},
    {"name", in_both, true, Rule::name},
    {"rules", in_package, false, Rule::rules},
};

constexpr KeySpec workspace_keys[] = {
    {"members", in_package, true, Rule::members},
};

constexpr KeySpec enumerated_feature_keys[] = {
    {"default", in_package, true, Rule::feature_default},
    {"values", in_package, true, Rule::feature_values},
};

constexpr KeySpec profile_keys[] = {
    {"debug", in_package, false, Rule::debug},
    {"dependencies", in_package, false, Rule::profile_dependencies},
    {"features", in_package, false, Rule::own_features},
    {"instrument", in_package, false, Rule::instrument},
    {"name", in_package, true, Rule::profile_name},
    {"opt", in_package, false, Rule::opt},
};

constexpr KeySpec dependency_keys[] = {
    {"branch", in_package, false, Rule::plain_string},
    {"features", in_package, false, Rule::own_features},
    {"git", in_package, true, Rule::url},
    {"package", in_package, false, Rule::name},
    {"rev", in_package, false, Rule::revision},
    {"tag", in_package, false, Rule::plain_string},
    {"when", in_package, false, Rule::when},
};

constexpr KeySpec install_keys[] = {
    {"files", in_package, true, Rule::install_files},
    {"to", in_package, true, Rule::directory},
    {"when", in_package, false, Rule::when},
};

constexpr KeySpec run_keys[] = {
    {"args", in_package, false, Rule::run_args},
    {"env", in_package, false, Rule::environment},
    {"labels", in_package, false, Rule::labels},
    {"name", in_package, false, Rule::name},
    {"timeout", in_package, false, Rule::timeout},
    {"when", in_package, false, Rule::when},
};

constexpr KeySpec system_headers_keys[] = {
    {"directory", in_package, true, Rule::directory},
    {"files", in_package, true, Rule::system_files},
    {"place", in_package, false, Rule::place},
};

constexpr KeySpec output_keys[] = {
    {"name", in_package, true, Rule::output_name},
    {"role", in_package, false, Rule::role},
};

constexpr KeySpec library_keys[] = {
    {"abi_version", in_package, false, Rule::abi_version},
    {"bundle", in_package, false, Rule::boolean},
    {"defines", in_package, false, Rule::defines},
    {"export", in_package, false, Rule::boolean},
    {"exports", in_package, false, Rule::exports},
    {"headers", in_both, false, Rule::headers},
    {"internal_headers", in_package, false, Rule::internal_headers},
    {"kind", in_both, false, Rule::none},
    {"link", in_both, false, Rule::link},
    {"link_words", in_both, false, Rule::link_words},
    {"name", in_both, true, Rule::name},
    {"public_defines", in_package, false, Rule::defines},
    {"sources", in_both, false, Rule::sources},
    {"system_headers", in_package, false, Rule::system_headers},
    {"type", in_package, false, Rule::library_type},
    {"uses", in_both, false, Rule::uses},
    {"when", in_package, false, Rule::when},
    {"whole", in_package, false, Rule::boolean},
};

constexpr KeySpec executable_keys[] = {
    {"defines", in_package, false, Rule::defines},
    {"install", in_package, false, Rule::boolean},
    {"kind", in_package, false, Rule::none},
    {"link", in_package, false, Rule::link},
    {"link_words", in_package, false, Rule::link_words},
    {"name", in_package, true, Rule::name},
    {"sources", in_package, false, Rule::sources},
    {"uses", in_package, false, Rule::uses},
    {"when", in_package, false, Rule::when},
};

constexpr KeySpec tool_keys[] = {
    {"defines", in_package, false, Rule::defines},
    {"export", in_package, false, Rule::boolean},
    {"external", in_package, false, Rule::program_name},
    {"kind", in_both, false, Rule::none},
    {"link", in_package, false, Rule::link},
    {"link_words", in_package, false, Rule::link_words},
    {"name", in_both, true, Rule::name},
    {"sources", in_both, false, Rule::sources},
    {"uses", in_both, false, Rule::uses},
    {"when", in_package, false, Rule::when},
};

constexpr KeySpec test_keys[] = {
    {"data", in_both, false, Rule::data},
    {"defines", in_package, false, Rule::defines},
    {"kind", in_both, false, Rule::none},
    {"link", in_package, false, Rule::link},
    {"link_words", in_package, false, Rule::link_words},
    {"name", in_both, true, Rule::name},
    {"program", in_package, false, Rule::reference},
    {"runner", in_package, false, Rule::name},
    {"runs", in_package, false, Rule::runs},
    {"sources", in_both, false, Rule::sources},
    {"uses", in_both, false, Rule::uses},
    {"when", in_package, false, Rule::when},
};

constexpr KeySpec test_set_keys[] = {
    {"data", in_package, false, Rule::data},
    {"defines", in_package, false, Rule::defines},
    {"kind", in_package, false, Rule::none},
    {"link", in_package, false, Rule::link},
    {"link_words", in_package, false, Rule::link_words},
    {"name", in_package, true, Rule::name},
    {"runner", in_package, false, Rule::name},
    {"runs", in_package, false, Rule::runs},
    {"sources", in_package, false, Rule::sources},
    {"tree", in_package, false, Rule::directory},
    {"uses", in_package, false, Rule::uses},
    {"when", in_package, false, Rule::when},
};

constexpr KeySpec generate_keys[] = {
    {"args", in_both, false, Rule::step_args},
    {"inputs", in_both, false, Rule::inputs},
    {"kind", in_both, false, Rule::none},
    {"name", in_both, true, Rule::name},
    {"outputs", in_both, true, Rule::outputs},
    {"tool", in_both, true, Rule::tool_reference},
};

// File entries, by form. `when` is admitted at conditioned positions only;
// in mir-program only in `sources` and `link` (3.7).
constexpr KeySpec path_entry_keys[] = {
    {"path", in_both, true, Rule::entry_path},
};
constexpr KeySpec conditioned_path_keys[] = {
    {"path", in_both, true, Rule::entry_path},
    {"when", in_both, false, Rule::when},
};
constexpr KeySpec package_conditioned_path_keys[] = {
    {"path", in_both, true, Rule::entry_path},
    {"when", in_package, false, Rule::when},
};
constexpr KeySpec tree_entry_keys[] = {
    {"tree", in_package, true, Rule::entry_tree},
};
constexpr KeySpec conditioned_tree_keys[] = {
    {"tree", in_package, true, Rule::entry_tree},
    {"when", in_package, false, Rule::when},
};
constexpr KeySpec step_entry_keys[] = {
    {"generated", in_both, true, Rule::entry_step},
    {"output", in_package, false, Rule::entry_output},
};
constexpr KeySpec fragment_entry_keys[] = {
    {"fragment", in_package, true, Rule::entry_step},
};
constexpr KeySpec system_entry_keys[] = {
    {"system", in_package, true, Rule::entry_system},
    {"when", in_package, false, Rule::when},
};
constexpr KeySpec uses_entry_keys[] = {
    {"ref", in_package, true, Rule::entry_ref},
    {"when", in_package, false, Rule::when},
};
constexpr KeySpec define_entry_keys[] = {
    {"define", in_package, true, Rule::entry_define},
    {"when", in_package, false, Rule::when},
};
constexpr KeySpec word_entry_keys[] = {
    {"when", in_both, false, Rule::when},
    {"word", in_both, true, Rule::entry_word},
};

template <usize Count>
constexpr View<KeySpec> specs(const KeySpec (&table)[Count]) noexcept {
    const View<KeySpec> view(table);
    return view;
}

// ---------------------------------------------------------------------------
// Root sections (3.2).

enum class SectionForm : u8 {
    table, // [k]
    array, // [[k]]
};

struct SectionSpec final {
    TextView name;
    u8 admits;
    SectionForm form;
};

constexpr SectionSpec section_specs[] = {
    {"dependencies", in_package, SectionForm::table},
    {"features", in_package, SectionForm::table},
    {"format", in_both, SectionForm::table},
    {"install", in_package, SectionForm::array},
    {"package", in_both, SectionForm::table},
    {"profile", in_package, SectionForm::array},
    {"target", in_both, SectionForm::array},
    {"workspace", in_package, SectionForm::table},
};

// ---------------------------------------------------------------------------
// Target kinds.

enum class TargetKind : u8 {
    library,
    executable,
    tool,
    test,
    test_set,
    generate,
    unknown,
};

TargetKind target_kind_of(const TextView text) noexcept {
    if (text == TextView("library")) return TargetKind::library;
    if (text == TextView("executable")) return TargetKind::executable;
    if (text == TextView("tool")) return TargetKind::tool;
    if (text == TextView("test")) return TargetKind::test;
    if (text == TextView("test_set")) return TargetKind::test_set;
    if (text == TextView("generate")) return TargetKind::generate;
    return TargetKind::unknown;
}

View<KeySpec> target_specs(const TargetKind kind) noexcept {
    switch (kind) {
    case TargetKind::library: return specs(library_keys);
    case TargetKind::executable: return specs(executable_keys);
    case TargetKind::tool: return specs(tool_keys);
    case TargetKind::test: return specs(test_keys);
    case TargetKind::test_set: return specs(test_set_keys);
    case TargetKind::generate: return specs(generate_keys);
    case TargetKind::unknown: break;
    }
    const View<KeySpec> none{};
    return none;
}

bool kind_admitted_in_program(const TargetKind kind) noexcept {
    const bool admitted = kind == TargetKind::library || kind == TargetKind::test || kind == TargetKind::tool ||
                          kind == TargetKind::generate;
    return admitted;
}

// ---------------------------------------------------------------------------
// File positions (3.6).

enum class FilePosition : u8 {
    sources,
    headers,
    internal_headers,
    system_files,
    data,
    link,
    inputs,
    install_files,
    exports,
};

enum class EntryForm : u8 {
    path,
    tree,
    whole_step,
    step_output,
    fragment,
    system,
    none,
};

bool position_conditioned(const FilePosition position) noexcept {
    const bool conditioned =
        position == FilePosition::sources || position == FilePosition::data || position == FilePosition::link;
    return conditioned;
}

// Whether the position admits the form in packages.
bool package_admits_form(const FilePosition position, const EntryForm form) noexcept {
    switch (position) {
    case FilePosition::sources:
        return form == EntryForm::path || form == EntryForm::tree || form == EntryForm::whole_step ||
               form == EntryForm::fragment;
    case FilePosition::headers:
    case FilePosition::internal_headers:
    case FilePosition::system_files:
        return form == EntryForm::path || form == EntryForm::tree;
    case FilePosition::data:
        return form == EntryForm::path || form == EntryForm::tree || form == EntryForm::step_output ||
               form == EntryForm::fragment;
    case FilePosition::link:
        return form == EntryForm::path || form == EntryForm::system;
    case FilePosition::inputs:
    case FilePosition::install_files:
        return form == EntryForm::path || form == EntryForm::tree || form == EntryForm::step_output;
    case FilePosition::exports:
        return form == EntryForm::path || form == EntryForm::step_output;
    }
    return false;
}

// Whether the position admits the form in mir-program (3.12: path entries
// and whole-step references only).
bool program_admits_form(const FilePosition position, const EntryForm form) noexcept {
    if (form == EntryForm::path) {
        const bool admitted = position == FilePosition::sources || position == FilePosition::headers ||
                              position == FilePosition::data || position == FilePosition::link ||
                              position == FilePosition::inputs;
        return admitted;
    }
    if (form == EntryForm::whole_step) return position == FilePosition::sources;
    return false;
}

bool extension_in(const TextView extension, const TextView* set, const usize count) noexcept {
    for (usize i = 0; i < count; ++i) {
        if (extension == set[i]) return true;
    }
    return false;
}

constexpr TextView package_source_extensions[] = {".c", ".cpp", ".cc", ".cxx", ".cppm", ".S", ".s",
                                                  ".h", ".hpp", ".hh", ".hxx", ".inc"};
constexpr TextView program_source_extensions[] = {".c", ".cpp", ".S", ".s", ".h", ".hpp"};
constexpr TextView package_header_extensions[] = {".h", ".hpp", ".hh", ".hxx", ".inc"};
constexpr TextView program_header_extensions[] = {".h", ".hpp"};
constexpr TextView link_extensions[] = {".tbd", ".def"};
constexpr TextView program_output_extensions[] = {".h", ".hpp", ".c", ".cpp", ".S", ".s"};

bool extension_admitted(const FilePosition position, const bool program, const TextView path) noexcept {
    const TextView extension = extension_of(path);
    switch (position) {
    case FilePosition::sources:
        if (program) return extension_in(extension, program_source_extensions, 6);
        return extension_in(extension, package_source_extensions, 12);
    case FilePosition::headers:
        if (program) return extension_in(extension, program_header_extensions, 2);
        return extension_in(extension, package_header_extensions, 5);
    case FilePosition::internal_headers:
    case FilePosition::system_files:
        return extension_in(extension, package_header_extensions, 5);
    case FilePosition::link:
        return extension_in(extension, link_extensions, 2);
    case FilePosition::data:
    case FilePosition::inputs:
    case FilePosition::install_files:
    case FilePosition::exports:
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// The checker.

constexpr TextView reserved_feature_names[] = {"os",    "arch",       "instrument", "opt",
                                               "debug", "rules",      "exceptions", "features"};

bool is_reserved_feature_name(const TextView name) noexcept {
    for (usize i = 0; i < 8; ++i) {
        if (name == reserved_feature_names[i]) return true;
    }
    return false;
}

struct Checker final {
    FailureBuilder& failures;
    const JsonDocument& tree;
    ManifestKind kind;
    TextView package_name;
    TargetKind target_kind;     // the target being checked
    FilePosition file_position; // the list being checked
    bool fragment;              // a fragment (6.2): its library holds no header roots
};

u8 kind_bit(const Checker& c) noexcept { return c.kind == ManifestKind::mir_program ? in_program : in_package; }

bool in_program_kind(const Checker& c) noexcept { return c.kind == ManifestKind::mir_program; }

bool check_value(Checker& c, Rule rule, JsonRef value) noexcept;
bool check_table(Checker& c, JsonRef table, View<KeySpec> keys, bool skip_kind) noexcept;

// C1 to C5 of one table: each member in document order (C1 its name, then
// C2 to C4 its value), then the absent required names. `skip_kind` leaves
// a target's kind, checked first by check_target.
bool check_table(Checker& c, const JsonRef table, const View<KeySpec> keys, const bool skip_kind) noexcept {
    MemberName names[name_capacity]{};
    if (keys.count() > name_capacity) return c.failures.fault(stxlib::ErrorKind::internal_failure);
    for (usize k = 0; k < keys.count(); ++k) {
        names[k].name = keys[k].name;
        names[k].required = keys[k].required;
    }
    MemberMatches matches{};
    if (!check_members(c.tree, table, View<MemberName>(names, keys.count()), matches)) {
        return c.failures.fault(stxlib::ErrorKind::internal_failure);
    }
    Optional<JsonRef> member = c.tree.first_child(table);
    u32 index = 0;
    while (member.present()) {
        const JsonRef value = *member.value();
        const TextView key = c.tree.key(value);
        const u32 name = index < matches.members ? matches.member_names[index] : member_unknown;
        const bool skipped = skip_kind && key == TextView("kind");
        if (!skipped) {
            c.failures.push_key(key);
            if (name == member_unknown) return c.failures.fail_name(ManifestClass::unknown_key, value);
            const bool header_root = key == TextView("system_headers") || key == TextView("internal_headers");
            if (c.fragment && header_root) return c.failures.fail_name(ManifestClass::unknown_key, value);
            const KeySpec& spec = keys[name];
            if ((spec.admits & kind_bit(c)) == 0) {
                return c.failures.fail_name(ManifestClass::mir_program_forbids, value);
            }
            if (!check_value(c, spec.rule, value)) return false;
            c.failures.pop();
        }
        member = c.tree.next_sibling(value);
        index = index + 1;
    }
    for (u32 a = 0; a < matches.absent; ++a) {
        const KeySpec& spec = keys[matches.absent_required[a]];
        if ((spec.admits & kind_bit(c)) != 0) return c.failures.fail_missing(table, spec.name, false);
    }
    return true;
}

// The member of `table` written later in the text, of two present members.
JsonRef later_member(const Checker& c, const JsonRef first, const JsonRef second) noexcept {
    const JsonPosition a = name_position(c.tree, first);
    const JsonPosition b = name_position(c.tree, second);
    if (a.byte_offset > b.byte_offset) return first;
    return second;
}

bool fail_conflict(Checker& c, const JsonRef first, const JsonRef second) noexcept {
    const JsonRef later = later_member(c, first, second);
    c.failures.push_key(c.tree.key(later));
    return c.failures.fail_name(ManifestClass::conflicting_keys, later);
}

// --- scalars ---------------------------------------------------------------

bool check_string(Checker& c, const JsonRef value) noexcept {
    if (!is_string(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    return true;
}

bool check_vocabulary(Checker& c, const JsonRef value, const Vocabulary& vocabulary) noexcept {
    if (!check_string(c, value)) return false;
    if (vocabulary_index(vocabulary, string_of(c.tree, value)) == member_unknown) {
        return c.failures.fail_value(ManifestClass::bad_value, value);
    }
    return true;
}

bool check_integer_range(Checker& c, const JsonRef value, const u64 low, const u64 high) noexcept {
    if (!is_integer(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    const u64 number = integer_of(c.tree, value);
    if (number < low || number > high) return c.failures.fail_value(ManifestClass::bad_value, value);
    return true;
}

bool check_name_value(Checker& c, const JsonRef value) noexcept {
    if (!check_string(c, value)) return false;
    if (!is_name(string_of(c.tree, value))) return c.failures.fail_value(ManifestClass::bad_name, value);
    return true;
}

bool check_path_value(Checker& c, const JsonRef value) noexcept {
    if (!check_string(c, value)) return false;
    if (!is_path(string_of(c.tree, value))) return c.failures.fail_value(ManifestClass::bad_path, value);
    return true;
}

bool check_reference_value(Checker& c, const JsonRef value) noexcept {
    if (!check_string(c, value)) return false;
    if (!is_reference(string_of(c.tree, value))) return c.failures.fail_value(ManifestClass::bad_name, value);
    return true;
}

// --- conditions (3.7) ------------------------------------------------------

bool check_condition_set(Checker& c, const JsonRef value, const Vocabulary& vocabulary) noexcept {
    if (is_string(c.tree, value)) {
        if (vocabulary_index(vocabulary, string_of(c.tree, value)) == member_unknown) {
            return c.failures.fail_value(ManifestClass::bad_condition, value);
        }
        return true;
    }
    if (!is_array(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    if (in_program_kind(c)) return c.failures.fail_value(ManifestClass::bad_condition, value);
    if (c.tree.child_count(value) == 0) return c.failures.fail_value(ManifestClass::bad_condition, value);
    u32 seen = 0; // bit v: value v already in the set (vocabularies hold at most 32 values)
    Optional<JsonRef> element = c.tree.first_child(value);
    u32 index = 0;
    while (element.present()) {
        const JsonRef item = *element.value();
        c.failures.push_index(index);
        if (!is_string(c.tree, item)) return c.failures.fail_value(ManifestClass::wrong_type, item);
        const u32 at = vocabulary_index(vocabulary, string_of(c.tree, item));
        if (at == member_unknown) return c.failures.fail_value(ManifestClass::bad_condition, item);
        if ((seen & (1u << at)) != 0) return c.failures.fail_value(ManifestClass::duplicate_value, item);
        seen = seen | (1u << at);
        c.failures.pop();
        element = c.tree.next_sibling(item);
        index = index + 1;
    }
    return true;
}

// A feature's condition value: a boolean, or a feature value or an array of
// distinct ones. Whether the feature is declared, and its type, are P1's.
bool check_feature_condition_value(Checker& c, const JsonRef value) noexcept {
    if (is_boolean(c.tree, value)) return true;
    if (is_string(c.tree, value)) {
        if (!is_feature_value(string_of(c.tree, value))) {
            return c.failures.fail_value(ManifestClass::bad_condition, value);
        }
        return true;
    }
    if (!is_array(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    if (c.tree.child_count(value) == 0) return c.failures.fail_value(ManifestClass::bad_condition, value);
    Optional<JsonRef> element = c.tree.first_child(value);
    u32 index = 0;
    while (element.present()) {
        const JsonRef item = *element.value();
        c.failures.push_index(index);
        if (!is_string(c.tree, item)) return c.failures.fail_value(ManifestClass::wrong_type, item);
        const TextView text = string_of(c.tree, item);
        if (!is_feature_value(text)) return c.failures.fail_value(ManifestClass::bad_condition, item);
        Optional<JsonRef> earlier = c.tree.first_child(value);
        while (earlier.present() && !(*earlier.value() == item)) {
            if (string_of(c.tree, *earlier.value()) == text) {
                return c.failures.fail_value(ManifestClass::duplicate_value, item);
            }
            earlier = c.tree.next_sibling(*earlier.value());
        }
        c.failures.pop();
        element = c.tree.next_sibling(item);
        index = index + 1;
    }
    return true;
}

bool check_when(Checker& c, const JsonRef value) noexcept {
    if (!is_object(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    if (c.tree.child_count(value) == 0) return c.failures.fail_value(ManifestClass::bad_condition, value);
    Optional<JsonRef> member = c.tree.first_child(value);
    while (member.present()) {
        const JsonRef slot = *member.value();
        const TextView key = c.tree.key(slot);
        c.failures.push_key(key);
        const bool os = key == TextView("os");
        const bool arch = key == TextView("arch");
        const bool instrument = key == TextView("instrument");
        const bool features = key == TextView("features");
        if (!os && !arch && !instrument && !features) {
            return c.failures.fail_name(ManifestClass::bad_condition, slot);
        }
        if (in_program_kind(c) && (instrument || features)) {
            return c.failures.fail_name(ManifestClass::mir_program_forbids, slot);
        }
        if (os && !check_condition_set(c, slot, os_vocabulary)) return false;
        if (arch && !check_condition_set(c, slot, arch_vocabulary)) return false;
        if (instrument && !check_condition_set(c, slot, instrument_vocabulary)) return false;
        if (features) {
            if (!is_object(c.tree, slot)) return c.failures.fail_value(ManifestClass::wrong_type, slot);
            if (c.tree.child_count(slot) == 0) return c.failures.fail_value(ManifestClass::bad_condition, slot);
            Optional<JsonRef> feature = c.tree.first_child(slot);
            while (feature.present()) {
                const JsonRef condition = *feature.value();
                const TextView name = c.tree.key(condition);
                c.failures.push_key(name);
                if (!is_name(name)) return c.failures.fail_name(ManifestClass::bad_name, condition);
                if (!check_feature_condition_value(c, condition)) return false;
                c.failures.pop();
                feature = c.tree.next_sibling(condition);
            }
        }
        c.failures.pop();
        member = c.tree.next_sibling(slot);
    }
    return true;
}

// --- file entries (3.6) ----------------------------------------------------

EntryForm entry_form_of(const Checker& c, const JsonRef entry) noexcept {
    if (is_string(c.tree, entry)) return EntryForm::path;
    if (!is_object(c.tree, entry)) return EntryForm::none;
    if (member_of(c.tree, entry, "path").present()) return EntryForm::path;
    if (member_of(c.tree, entry, "tree").present()) return EntryForm::tree;
    if (member_of(c.tree, entry, "generated").present()) {
        if (member_of(c.tree, entry, "output").present()) return EntryForm::step_output;
        return EntryForm::whole_step;
    }
    if (member_of(c.tree, entry, "fragment").present()) return EntryForm::fragment;
    if (member_of(c.tree, entry, "system").present()) return EntryForm::system;
    return EntryForm::none;
}

View<KeySpec> entry_keys(const Checker& c, const EntryForm form) noexcept {
    const bool conditioned = position_conditioned(c.file_position);
    switch (form) {
    case EntryForm::path:
        if (!conditioned) return specs(path_entry_keys);
        if (c.file_position == FilePosition::data) return specs(package_conditioned_path_keys);
        return specs(conditioned_path_keys);
    case EntryForm::tree:
        if (!conditioned) return specs(tree_entry_keys);
        return specs(conditioned_tree_keys);
    case EntryForm::whole_step:
    case EntryForm::step_output:
        return specs(step_entry_keys);
    case EntryForm::fragment:
        return specs(fragment_entry_keys);
    case EntryForm::system:
        return specs(system_entry_keys);
    case EntryForm::none:
        break;
    }
    const View<KeySpec> none{};
    return none;
}

// The path of a file entry, checked: the path rule, then its extension.
bool check_entry_path(Checker& c, const JsonRef value) noexcept {
    if (!check_path_value(c, value)) return false;
    if (!extension_admitted(c.file_position, in_program_kind(c), string_of(c.tree, value))) {
        return c.failures.fail_value(ManifestClass::bad_extension, value);
    }
    return true;
}

bool check_file_entry(Checker& c, const JsonRef entry) noexcept {
    const EntryForm form = entry_form_of(c, entry);
    if (form == EntryForm::none) return c.failures.fail_value(ManifestClass::wrong_type, entry);
    if (!package_admits_form(c.file_position, form)) return c.failures.fail_value(ManifestClass::wrong_type, entry);
    if (in_program_kind(c) && !program_admits_form(c.file_position, form)) {
        return c.failures.fail_value(ManifestClass::mir_program_forbids, entry);
    }
    if (is_string(c.tree, entry)) return check_entry_path(c, entry);
    return check_table(c, entry, entry_keys(c, form), false);
}

bool check_file_list(Checker& c, const JsonRef value, const FilePosition position) noexcept {
    if (!is_array(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    const FilePosition saved = c.file_position;
    c.file_position = position;
    Optional<JsonRef> element = c.tree.first_child(value);
    u32 index = 0;
    while (element.present()) {
        const JsonRef entry = *element.value();
        c.failures.push_index(index);
        if (!check_file_entry(c, entry)) return false;
        c.failures.pop();
        element = c.tree.next_sibling(entry);
        index = index + 1;
    }
    c.file_position = saved;
    return true;
}

// A list of strings or entry tables `{ <key>, when }`: uses, defines, words.
bool check_conditioned_list(Checker& c, const JsonRef value, const Rule string_rule,
                            const View<KeySpec> object_keys) noexcept {
    if (!is_array(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    Optional<JsonRef> element = c.tree.first_child(value);
    u32 index = 0;
    while (element.present()) {
        const JsonRef entry = *element.value();
        c.failures.push_index(index);
        if (is_string(c.tree, entry)) {
            if (!check_value(c, string_rule, entry)) return false;
        } else if (is_object(c.tree, entry)) {
            const bool words = string_rule == Rule::entry_word;
            if (in_program_kind(c) && !words) {
                return c.failures.fail_value(ManifestClass::mir_program_forbids, entry);
            }
            if (!check_table(c, entry, object_keys, false)) return false;
        } else {
            return c.failures.fail_value(ManifestClass::wrong_type, entry);
        }
        c.failures.pop();
        element = c.tree.next_sibling(entry);
        index = index + 1;
    }
    return true;
}

// A list of strings, each by `rule`; with `distinct`, a repeat is
// duplicate-value at the later.
bool check_string_list(Checker& c, const JsonRef value, const Rule rule, const bool distinct) noexcept {
    if (!is_array(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    Optional<JsonRef> element = c.tree.first_child(value);
    u32 index = 0;
    while (element.present()) {
        const JsonRef item = *element.value();
        c.failures.push_index(index);
        if (!check_string(c, item)) return false;
        if (!check_value(c, rule, item)) return false;
        if (distinct) {
            const TextView text = string_of(c.tree, item);
            Optional<JsonRef> earlier = c.tree.first_child(value);
            while (earlier.present() && !(*earlier.value() == item)) {
                if (string_of(c.tree, *earlier.value()) == text) {
                    return c.failures.fail_value(ManifestClass::duplicate_value, item);
                }
                earlier = c.tree.next_sibling(*earlier.value());
            }
        }
        c.failures.pop();
        element = c.tree.next_sibling(item);
        index = index + 1;
    }
    return true;
}

// --- outputs and runs ------------------------------------------------------

bool check_outputs(Checker& c, const JsonRef value) noexcept {
    if (!is_array(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    if (c.tree.child_count(value) == 0) return c.failures.fail_value(ManifestClass::bad_value, value);
    bool fragment = false;
    Optional<JsonRef> element = c.tree.first_child(value);
    u32 index = 0;
    while (element.present()) {
        const JsonRef output = *element.value();
        c.failures.push_index(index);
        if (is_string(c.tree, output)) {
            if (!is_output_name(string_of(c.tree, output))) return c.failures.fail_value(ManifestClass::bad_path, output);
            if (in_program_kind(c) && !extension_in(extension_of(string_of(c.tree, output)),
                                                    program_output_extensions, 6)) {
                return c.failures.fail_value(ManifestClass::bad_extension, output);
            }
        } else if (is_object(c.tree, output)) {
            if (in_program_kind(c)) return c.failures.fail_value(ManifestClass::mir_program_forbids, output);
            if (!check_table(c, output, specs(output_keys), false)) return false;
            const Optional<JsonRef> role = member_of(c.tree, output, "role");
            if (role.present() && string_of(c.tree, *role.value()) == TextView("fragment")) fragment = true;
        } else {
            return c.failures.fail_value(ManifestClass::wrong_type, output);
        }
        c.failures.pop();
        element = c.tree.next_sibling(output);
        index = index + 1;
    }
    // A step with a fragment output has exactly that one output (3.10).
    if (fragment && c.tree.child_count(value) != 1) return c.failures.fail_value(ManifestClass::bad_value, value);
    return true;
}

bool check_runs(Checker& c, const JsonRef value) noexcept {
    if (!is_array(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    Optional<JsonRef> element = c.tree.first_child(value);
    u32 index = 0;
    while (element.present()) {
        const JsonRef run = *element.value();
        c.failures.push_index(index);
        if (!is_object(c.tree, run)) return c.failures.fail_value(ManifestClass::wrong_type, run);
        if (!check_table(c, run, specs(run_keys), false)) return false;
        c.failures.pop();
        element = c.tree.next_sibling(run);
        index = index + 1;
    }
    // Run names are distinct within a test of more than one run (3.9): a
    // repeat is duplicate-value at the later run's name.
    if (c.tree.child_count(value) < 2) return true;
    element = c.tree.first_child(value);
    index = 0;
    while (element.present()) {
        const JsonRef run = *element.value();
        const Optional<JsonRef> name = member_of(c.tree, run, "name");
        const TextView text = name.present() ? string_of(c.tree, *name.value()) : TextView();
        Optional<JsonRef> earlier = c.tree.first_child(value);
        while (earlier.present() && !(*earlier.value() == run)) {
            const Optional<JsonRef> other = member_of(c.tree, *earlier.value(), "name");
            const TextView other_text = other.present() ? string_of(c.tree, *other.value()) : TextView();
            if (other_text == text) {
                c.failures.push_index(index);
                if (name.present()) {
                    c.failures.push_key("name");
                    return c.failures.fail_value(ManifestClass::duplicate_value, *name.value());
                }
                return c.failures.fail_value(ManifestClass::duplicate_value, run);
            }
            earlier = c.tree.next_sibling(*earlier.value());
        }
        element = c.tree.next_sibling(run);
        index = index + 1;
    }
    return true;
}

// --- author-named tables ---------------------------------------------------

// `<own feature> = <boolean or value>`: a profile's or dependency's features.
bool check_feature_assignments(Checker& c, const JsonRef value) noexcept {
    if (!is_object(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    Optional<JsonRef> member = c.tree.first_child(value);
    while (member.present()) {
        const JsonRef assigned = *member.value();
        const TextView name = c.tree.key(assigned);
        c.failures.push_key(name);
        if (!is_name(name)) return c.failures.fail_name(ManifestClass::bad_name, assigned);
        if (is_string(c.tree, assigned)) {
            if (!is_feature_value(string_of(c.tree, assigned))) {
                return c.failures.fail_value(ManifestClass::bad_value, assigned);
            }
        } else if (!is_boolean(c.tree, assigned)) {
            return c.failures.fail_value(ManifestClass::wrong_type, assigned);
        }
        c.failures.pop();
        member = c.tree.next_sibling(assigned);
    }
    return true;
}

bool check_profile_dependencies(Checker& c, const JsonRef value) noexcept {
    if (!is_object(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    Optional<JsonRef> member = c.tree.first_child(value);
    while (member.present()) {
        const JsonRef features = *member.value();
        const TextView name = c.tree.key(features);
        c.failures.push_key(name);
        if (!is_name(name)) return c.failures.fail_name(ManifestClass::bad_name, features);
        if (!check_feature_assignments(c, features)) return false;
        c.failures.pop();
        member = c.tree.next_sibling(features);
    }
    return true;
}

bool check_environment(Checker& c, const JsonRef value) noexcept {
    if (!is_object(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    Optional<JsonRef> member = c.tree.first_child(value);
    while (member.present()) {
        const JsonRef variable = *member.value();
        const TextView name = c.tree.key(variable);
        c.failures.push_key(name);
        if (!is_environment_key(name)) return c.failures.fail_name(ManifestClass::bad_name, variable);
        if (is_reserved_environment_key(name)) return c.failures.fail_name(ManifestClass::reserved_name, variable);
        if (!check_string(c, variable)) return false;
        c.failures.pop();
        member = c.tree.next_sibling(variable);
    }
    return true;
}

// --- system headers --------------------------------------------------------

bool check_system_headers(Checker& c, const JsonRef value) noexcept {
    if (!is_object(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    return check_table(c, value, specs(system_headers_keys), false);
}

// --- words ----------------------------------------------------------------

// A word of 3.1; a step literal is never exactly --in or --out.
bool check_word_rule(Checker& c, const Rule rule, const JsonRef item) noexcept {
    const TextView text = string_of(c.tree, item);
    if (!is_word(text)) return c.failures.fail_value(ManifestClass::bad_value, item);
    if (rule == Rule::step_word && (text == TextView("--in") || text == TextView("--out"))) {
        return c.failures.fail_value(ManifestClass::bad_value, item);
    }
    return true;
}

// --- the value rules -------------------------------------------------------

bool check_value(Checker& c, const Rule rule, const JsonRef value) noexcept {
    switch (rule) {
    case Rule::none:
        return true;
    case Rule::name:
        return check_name_value(c, value);
    case Rule::boolean:
        if (!is_boolean(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
        return true;
    case Rule::rules:
        return check_vocabulary(c, value, rules_vocabulary);
    case Rule::place:
        return check_vocabulary(c, value, place_vocabulary);
    case Rule::library_type: {
        if (!check_string(c, value)) return false;
        const TextView text = string_of(c.tree, value);
        if (text != TextView("static") && text != TextView("shared")) {
            return c.failures.fail_value(ManifestClass::bad_value, value);
        }
        return true;
    }
    case Rule::opt:
        return check_vocabulary(c, value, opt_vocabulary);
    case Rule::debug:
        return check_vocabulary(c, value, debug_vocabulary);
    case Rule::instrument:
        return check_vocabulary(c, value, instrument_vocabulary);
    case Rule::profile_name: {
        if (!check_name_value(c, value)) return false;
        const TextView text = string_of(c.tree, value);
        if (text == TextView("release") || text == TextView("sanitize")) {
            return c.failures.fail_value(ManifestClass::reserved_name, value);
        }
        return true;
    }
    case Rule::url:
        if (!check_string(c, value)) return false;
        if (!is_url(string_of(c.tree, value))) return c.failures.fail_value(ManifestClass::bad_value, value);
        return true;
    case Rule::plain_string:
        return check_string(c, value);
    case Rule::revision:
        if (!check_string(c, value)) return false;
        if (!is_revision(string_of(c.tree, value))) return c.failures.fail_value(ManifestClass::bad_value, value);
        return true;
    case Rule::program_name:
        if (!check_string(c, value)) return false;
        if (!is_program_name(string_of(c.tree, value))) {
            return c.failures.fail_value(ManifestClass::bad_value, value);
        }
        return true;
    case Rule::directory:
        return check_path_value(c, value);
    case Rule::abi_version:
        return check_integer_range(c, value, 1, 999);
    case Rule::timeout:
        return check_integer_range(c, value, 1, 3600);
    case Rule::reference:
        return check_reference_value(c, value);
    case Rule::tool_reference: {
        if (!check_string(c, value)) return false;
        if (string_of(c.tree, value) == TextView("@epochs")) {
            if (in_program_kind(c)) return true;
            return c.failures.fail_value(ManifestClass::bad_value, value);
        }
        return check_reference_value(c, value);
    }
    case Rule::role:
        return check_vocabulary(c, value, role_vocabulary);
    case Rule::output_name:
        if (!check_string(c, value)) return false;
        if (!is_output_name(string_of(c.tree, value))) return c.failures.fail_value(ManifestClass::bad_path, value);
        return true;
    case Rule::environment:
        return check_environment(c, value);
    case Rule::sources:
        return check_file_list(c, value, FilePosition::sources);
    case Rule::headers:
        return check_file_list(c, value, FilePosition::headers);
    case Rule::internal_headers:
        return check_file_list(c, value, FilePosition::internal_headers);
    case Rule::system_files:
        if (!check_file_list(c, value, FilePosition::system_files)) return false;
        if (c.tree.child_count(value) == 0) return c.failures.fail_value(ManifestClass::bad_value, value);
        return true;
    case Rule::data:
        return check_file_list(c, value, FilePosition::data);
    case Rule::link:
        return check_file_list(c, value, FilePosition::link);
    case Rule::inputs:
        return check_file_list(c, value, FilePosition::inputs);
    case Rule::install_files:
        if (!check_file_list(c, value, FilePosition::install_files)) return false;
        if (c.tree.child_count(value) == 0) return c.failures.fail_value(ManifestClass::bad_value, value);
        return true;
    case Rule::exports: {
        const FilePosition saved = c.file_position;
        c.file_position = FilePosition::exports;
        if (!check_file_entry(c, value)) return false;
        c.file_position = saved;
        return true;
    }
    case Rule::uses:
        return check_conditioned_list(c, value, Rule::entry_ref, specs(uses_entry_keys));
    case Rule::defines:
        return check_conditioned_list(c, value, Rule::entry_define, specs(define_entry_keys));
    case Rule::link_words:
        return check_conditioned_list(c, value, Rule::entry_word, specs(word_entry_keys));
    case Rule::step_args:
        return check_string_list(c, value, Rule::step_word, false);
    case Rule::run_args:
        return check_string_list(c, value, Rule::run_word, false);
    case Rule::step_word:
    case Rule::run_word:
        return check_word_rule(c, rule, value);
    case Rule::outputs:
        return check_outputs(c, value);
    case Rule::labels:
        return check_string_list(c, value, Rule::name, true);
    case Rule::runs:
        return check_runs(c, value);
    case Rule::members:
        if (!check_string_list(c, value, Rule::directory, true)) return false;
        if (c.tree.child_count(value) == 0) return c.failures.fail_value(ManifestClass::bad_value, value);
        return true;
    case Rule::feature_values:
        if (!check_string_list(c, value, Rule::feature_default, true)) return false;
        if (c.tree.child_count(value) == 0) return c.failures.fail_value(ManifestClass::bad_value, value);
        return true;
    case Rule::feature_default:
        if (!check_string(c, value)) return false;
        if (!is_feature_value(string_of(c.tree, value))) {
            return c.failures.fail_value(ManifestClass::bad_value, value);
        }
        return true;
    case Rule::when:
        return check_when(c, value);
    case Rule::system_headers:
        return check_system_headers(c, value);
    case Rule::own_features:
        return check_feature_assignments(c, value);
    case Rule::profile_dependencies:
        return check_profile_dependencies(c, value);
    case Rule::entry_path:
        return check_entry_path(c, value);
    case Rule::entry_tree:
        return check_path_value(c, value);
    case Rule::entry_step:
        return check_name_value(c, value);
    case Rule::entry_output:
        if (!check_string(c, value)) return false;
        if (!is_output_name(string_of(c.tree, value))) return c.failures.fail_value(ManifestClass::bad_path, value);
        return true;
    case Rule::entry_system:
        if (!check_string(c, value)) return false;
        if (!is_program_name(string_of(c.tree, value))) {
            return c.failures.fail_value(ManifestClass::bad_value, value);
        }
        return true;
    case Rule::entry_ref:
        return check_reference_value(c, value);
    case Rule::entry_define:
        if (!check_string(c, value)) return false;
        if (!is_define(string_of(c.tree, value))) return c.failures.fail_value(ManifestClass::bad_value, value);
        return true;
    case Rule::entry_word:
        if (!check_string(c, value)) return false;
        if (!is_word(string_of(c.tree, value))) return c.failures.fail_value(ManifestClass::bad_value, value);
        return true;
    }
    return c.failures.fault(stxlib::ErrorKind::internal_failure);
}


// --- C6 and C7 of a target -------------------------------------------------

// The string node holding an entry's path or tree, or none.
Optional<JsonRef> entry_text(const Checker& c, const JsonRef entry) noexcept {
    if (is_string(c.tree, entry)) return Optional<JsonRef>::of(entry);
    const Optional<JsonRef> path = member_of(c.tree, entry, "path");
    if (path.present()) return path;
    const Optional<JsonRef> tree = member_of(c.tree, entry, "tree");
    return tree;
}

bool entry_is_tree(const Checker& c, const JsonRef entry) noexcept {
    if (is_string(c.tree, entry)) return false;
    return member_of(c.tree, entry, "tree").present();
}

// "Under" (3.9): a path entry's path begins `<root>/` with a segment below
// it; a tree entry's path is `<root>` itself or begins `<root>/`.
bool entry_under(const Checker& c, const JsonRef entry, const TextView text, const TextView root) noexcept {
    if (entry_is_tree(c, entry)) return path_at_or_below(text, root);
    if (text.count() <= root.count() + 1) return false;
    const bool below = starts_with_text(text, root) && text.data()[root.count()] == '/';
    return below;
}

bool fail_entry(Checker& c, const ManifestClass error_class, const TextView key, const u32 index,
                const JsonRef node) noexcept {
    c.failures.push_key(key);
    c.failures.push_index(index);
    return c.failures.fail_value(error_class, node);
}

// Whether a link entry's `when.os` is exactly the one system `os`.
bool when_os_is_exactly(const Checker& c, const JsonRef entry, const TextView os) noexcept {
    if (is_string(c.tree, entry)) return false;
    const Optional<JsonRef> when = member_of(c.tree, entry, "when");
    if (!when.present()) return false;
    const Optional<JsonRef> systems = member_of(c.tree, *when.value(), "os");
    if (!systems.present()) return false;
    const JsonRef value = *systems.value();
    if (is_string(c.tree, value)) return string_of(c.tree, value) == os;
    if (c.tree.child_count(value) != 1) return false;
    const Optional<JsonRef> only = c.tree.first_child(value);
    return string_of(c.tree, *only.value()) == os;
}

bool check_link_without_os(Checker& c, const JsonRef target) noexcept {
    const Optional<JsonRef> link = member_of(c.tree, target, "link");
    if (!link.present()) return true;
    Optional<JsonRef> element = c.tree.first_child(*link.value());
    u32 index = 0;
    while (element.present()) {
        const JsonRef entry = *element.value();
        const Optional<JsonRef> text = entry_text(c, entry);
        if (text.present()) {
            const TextView extension = extension_of(string_of(c.tree, *text.value()));
            const bool tbd = extension == TextView(".tbd");
            const bool def = extension == TextView(".def");
            if ((tbd && !when_os_is_exactly(c, entry, "macos")) || (def && !when_os_is_exactly(c, entry, "windows"))) {
                return fail_entry(c, ManifestClass::link_without_os, "link", index, entry);
            }
        }
        element = c.tree.next_sibling(entry);
        index = index + 1;
    }
    return true;
}

// Every entry of `list` must lie under `root` (header-outside-interface).
bool check_list_under(Checker& c, const JsonRef list, const TextView key, const TextView root) noexcept {
    Optional<JsonRef> element = c.tree.first_child(list);
    u32 index = 0;
    while (element.present()) {
        const JsonRef entry = *element.value();
        const Optional<JsonRef> text = entry_text(c, entry);
        if (text.present() && !entry_under(c, entry, string_of(c.tree, *text.value()), root)) {
            c.failures.push_key(key);
            c.failures.push_index(index);
            return c.failures.fail_value(ManifestClass::header_outside_interface, *text.value());
        }
        element = c.tree.next_sibling(entry);
        index = index + 1;
    }
    return true;
}

bool check_header_interfaces(Checker& c, const JsonRef target) noexcept {
    const Optional<JsonRef> headers = member_of(c.tree, target, "headers");
    if (headers.present()) {
        if (in_program_kind(c)) {
            // include/mir/<program>/: the root below which a header lies.
            char prefix[96]{};
            const TextView head("include/mir/");
            usize count = 0;
            for (usize i = 0; i < head.count(); ++i) prefix[count++] = head.data()[i];
            for (usize i = 0; i < c.package_name.count() && count < 95; ++i) prefix[count++] = c.package_name.data()[i];
            const stxlib::OperationResult<TextView> root = stxlib::validate_utf8(prefix, count);
            if (root.value() == nullptr) return c.failures.fault(stxlib::ErrorKind::internal_failure);
            if (!check_list_under(c, *headers.value(), "headers", *root.value())) return false;
        } else if (!check_list_under(c, *headers.value(), "headers", "include")) {
            return false;
        }
    }
    const Optional<JsonRef> internal = member_of(c.tree, target, "internal_headers");
    if (internal.present() && !check_list_under(c, *internal.value(), "internal_headers", "src")) return false;
    const Optional<JsonRef> system = member_of(c.tree, target, "system_headers");
    if (system.present()) {
        const Optional<JsonRef> directory = member_of(c.tree, *system.value(), "directory");
        const Optional<JsonRef> files = member_of(c.tree, *system.value(), "files");
        if (directory.present() && files.present()) {
            c.failures.push_key("system_headers");
            if (!check_list_under(c, *files.value(), "files", string_of(c.tree, *directory.value()))) return false;
            c.failures.pop();
        }
    }
    return true;
}

bool check_source_in_include(Checker& c, const JsonRef target) noexcept {
    const TextView keys[] = {"data", "link", "sources"};
    for (usize k = 0; k < 3; ++k) {
        const Optional<JsonRef> list = member_of(c.tree, target, keys[k]);
        if (!list.present()) continue;
        Optional<JsonRef> element = c.tree.first_child(*list.value());
        u32 index = 0;
        while (element.present()) {
            const JsonRef entry = *element.value();
            const Optional<JsonRef> text = entry_text(c, entry);
            if (text.present() && path_at_or_below(string_of(c.tree, *text.value()), "include")) {
                c.failures.push_key(keys[k]);
                c.failures.push_index(index);
                return c.failures.fail_value(ManifestClass::source_in_include, *text.value());
            }
            element = c.tree.next_sibling(entry);
            index = index + 1;
        }
    }
    return true;
}

// An @epochs step (3.10): one literal, a decimal 0 to 255; no input; two
// outputs, one .hpp and one .cpp. Reported at the offending key's value, or
// at the step's header for an absent `args`.
bool check_epochs_step(Checker& c, const JsonRef target) noexcept {
    const Optional<JsonRef> tool = member_of(c.tree, target, "tool");
    if (!tool.present() || string_of(c.tree, *tool.value()) != TextView("@epochs")) return true;
    const Optional<JsonRef> args = member_of(c.tree, target, "args");
    if (!args.present()) {
        c.failures.push_key("args");
        return c.failures.fail_value(ManifestClass::bad_epochs_step, target);
    }
    const Optional<JsonRef> literal = c.tree.first_child(*args.value());
    if (c.tree.child_count(*args.value()) != 1 || !is_epochs_literal(string_of(c.tree, *literal.value()))) {
        c.failures.push_key("args");
        return c.failures.fail_value(ManifestClass::bad_epochs_step, *args.value());
    }
    const Optional<JsonRef> inputs = member_of(c.tree, target, "inputs");
    if (inputs.present() && c.tree.child_count(*inputs.value()) != 0) {
        c.failures.push_key("inputs");
        return c.failures.fail_value(ManifestClass::bad_epochs_step, *inputs.value());
    }
    const Optional<JsonRef> outputs = member_of(c.tree, target, "outputs");
    u32 headers = 0;
    u32 sources = 0;
    Optional<JsonRef> element = c.tree.first_child(*outputs.value());
    while (element.present()) {
        const TextView name = string_of(c.tree, *element.value());
        if (extension_of(name) == TextView(".hpp")) headers = headers + 1;
        if (extension_of(name) == TextView(".cpp")) sources = sources + 1;
        element = c.tree.next_sibling(*element.value());
    }
    if (c.tree.child_count(*outputs.value()) != 2 || headers != 1 || sources != 1) {
        c.failures.push_key("outputs");
        return c.failures.fail_value(ManifestClass::bad_epochs_step, *outputs.value());
    }
    return true;
}

usize list_count(const Checker& c, const JsonRef target, const TextView key) noexcept {
    const Optional<JsonRef> list = member_of(c.tree, target, key);
    if (!list.present() || !is_array(c.tree, *list.value())) return 0;
    return c.tree.child_count(*list.value());
}

// 3.12: a module holds a header, source or whole-step entry; a test a
// source and a use; a tool a source.
bool check_empty_program_target(Checker& c, const JsonRef target) noexcept {
    bool empty = false;
    if (c.target_kind == TargetKind::library) {
        empty = list_count(c, target, "headers") + list_count(c, target, "sources") == 0;
    } else if (c.target_kind == TargetKind::test) {
        empty = list_count(c, target, "sources") == 0 || list_count(c, target, "uses") == 0;
    } else if (c.target_kind == TargetKind::tool) {
        empty = list_count(c, target, "sources") == 0;
    }
    if (empty) return c.failures.fail_value(ManifestClass::empty_target, target);
    return true;
}

constexpr usize list_bound = 16384;
constexpr usize program_record_bound = 4096;

// 1.4's schema counts of one target, its lists in canonical order: one
// list's entries; in mir-program, all lists of a target together; a step's
// inputs and outputs; a test's runs.
bool check_target_counts(Checker& c, const JsonRef target, const View<KeySpec> keys) noexcept {
    const bool program = in_program_kind(c);
    usize total = 0;
    for (usize k = 0; k < keys.count(); ++k) {
        const TextView key = keys[k].name;
        const Optional<JsonRef> member = member_of(c.tree, target, key);
        if (!member.present() || !is_array(c.tree, *member.value())) continue;
        const JsonRef list = *member.value();
        const usize count = c.tree.child_count(list);
        usize bound = list_bound;
        const bool step_list = key == TextView("inputs") || key == TextView("outputs");
        if (step_list) bound = program ? 256 : 4096;
        if (key == TextView("runs")) bound = 64;
        const bool records = program && c.target_kind != TargetKind::generate;
        if (records && total + count > program_record_bound) {
            const usize at = program_record_bound - total;
            const Optional<JsonRef> entry = c.tree.element(list, at);
            return fail_entry(c, ManifestClass::count_limit, key, static_cast<u32>(at), *entry.value());
        }
        if (count > bound) {
            const Optional<JsonRef> entry = c.tree.element(list, bound);
            return fail_entry(c, ManifestClass::count_limit, key, static_cast<u32>(bound), *entry.value());
        }
        total = total + count;
    }
    const Optional<JsonRef> system = member_of(c.tree, target, "system_headers");
    if (system.present()) {
        const Optional<JsonRef> files = member_of(c.tree, *system.value(), "files");
        if (files.present() && c.tree.child_count(*files.value()) > list_bound) {
            const Optional<JsonRef> entry = c.tree.element(*files.value(), list_bound);
            c.failures.push_key("system_headers");
            return fail_entry(c, ManifestClass::count_limit, "files", static_cast<u32>(list_bound), *entry.value());
        }
    }
    return true;
}

bool check_target_conflicts(Checker& c, const JsonRef target) noexcept {
    if (c.target_kind == TargetKind::library) {
        const Optional<JsonRef> type = member_of(c.tree, target, "type");
        const bool shared = type.present() && string_of(c.tree, *type.value()) == TextView("shared");
        const Optional<JsonRef> exports = member_of(c.tree, target, "exports");
        if (shared && !exports.present()) return c.failures.fail_missing(target, "exports", false);
        if (shared) {
            const Optional<JsonRef> whole = member_of(c.tree, target, "whole");
            if (whole.present() && boolean_of(c.tree, *whole.value())) {
                return fail_conflict(c, *type.value(), *whole.value());
            }
            const Optional<JsonRef> bundle = member_of(c.tree, target, "bundle");
            if (bundle.present() && boolean_of(c.tree, *bundle.value())) {
                return fail_conflict(c, *type.value(), *bundle.value());
            }
            return true;
        }
        // exports and abi_version are admitted only on a shared library.
        const Optional<JsonRef> abi = member_of(c.tree, target, "abi_version");
        if (exports.present()) {
            c.failures.push_key("exports");
            return c.failures.fail_name(ManifestClass::conflicting_keys, *exports.value());
        }
        if (abi.present()) {
            c.failures.push_key("abi_version");
            return c.failures.fail_name(ManifestClass::conflicting_keys, *abi.value());
        }
        return true;
    }
    TextView exclusive{};
    if (c.target_kind == TargetKind::tool) exclusive = "external";
    if (c.target_kind == TargetKind::test) exclusive = "program";
    if (exclusive.empty()) return true;
    const Optional<JsonRef> first = member_of(c.tree, target, exclusive);
    if (!first.present()) return true;
    const Optional<JsonRef> sources = member_of(c.tree, target, "sources");
    if (sources.present()) return fail_conflict(c, *first.value(), *sources.value());
    const Optional<JsonRef> uses = member_of(c.tree, target, "uses");
    if (uses.present()) return fail_conflict(c, *first.value(), *uses.value());
    return true;
}

// One element of `target`: its kind first (step 2), then C1 to C5 of its
// kind's table, then C6 and C7.
bool check_target(Checker& c, const JsonRef target) noexcept {
    const Optional<JsonRef> kind = member_of(c.tree, target, "kind");
    if (!kind.present()) return c.failures.fail_missing(target, "kind", false);
    c.failures.push_key("kind");
    const JsonRef kind_value = *kind.value();
    if (!is_string(c.tree, kind_value)) return c.failures.fail_value(ManifestClass::wrong_type, kind_value);
    const TargetKind target_kind = target_kind_of(string_of(c.tree, kind_value));
    if (target_kind == TargetKind::unknown) return c.failures.fail_value(ManifestClass::bad_value, kind_value);
    if (in_program_kind(c) && !kind_admitted_in_program(target_kind)) {
        return c.failures.fail_value(ManifestClass::mir_program_forbids, kind_value);
    }
    c.failures.pop();
    c.target_kind = target_kind;
    const View<KeySpec> keys = target_specs(target_kind);
    if (!check_table(c, target, keys, true)) return false;
    if (!check_target_conflicts(c, target)) return false;
    if (!check_link_without_os(c, target)) return false;
    if (target_kind == TargetKind::library && !check_header_interfaces(c, target)) return false;
    if (!check_source_in_include(c, target)) return false;
    if (in_program_kind(c) && target_kind == TargetKind::generate && !check_epochs_step(c, target)) return false;
    if (in_program_kind(c) && !check_empty_program_target(c, target)) return false;
    if (!check_target_counts(c, target, keys)) return false;
    return true;
}

// --- sections --------------------------------------------------------------

// C7 of an author-named table: more than `bound` members is count-limit at
// the first member past the bound.
bool check_member_count(Checker& c, const JsonRef table, const usize bound) noexcept {
    if (c.tree.child_count(table) <= bound) return true;
    Optional<JsonRef> member = c.tree.first_child(table);
    for (usize i = 0; i < bound; ++i) member = c.tree.next_sibling(*member.value());
    c.failures.push_key(c.tree.key(*member.value()));
    return c.failures.fail_name(ManifestClass::count_limit, *member.value());
}

bool check_features_section(Checker& c, const JsonRef section) noexcept {
    Optional<JsonRef> member = c.tree.first_child(section);
    while (member.present()) {
        const JsonRef feature = *member.value();
        const TextView name = c.tree.key(feature);
        c.failures.push_key(name);
        if (!is_name(name)) return c.failures.fail_name(ManifestClass::bad_name, feature);
        if (is_reserved_feature_name(name)) return c.failures.fail_name(ManifestClass::reserved_name, feature);
        if (is_object(c.tree, feature)) {
            if (!check_table(c, feature, specs(enumerated_feature_keys), false)) return false;
            const JsonRef values = *member_of(c.tree, feature, "values").value();
            const JsonRef fallback = *member_of(c.tree, feature, "default").value();
            if (c.tree.child_count(values) > 64) {
                const Optional<JsonRef> entry = c.tree.element(values, 64);
                return fail_entry(c, ManifestClass::count_limit, "values", 64, *entry.value());
            }
            const TextView chosen = string_of(c.tree, fallback);
            bool found = false;
            Optional<JsonRef> value = c.tree.first_child(values);
            while (value.present()) {
                if (string_of(c.tree, *value.value()) == chosen) found = true;
                value = c.tree.next_sibling(*value.value());
            }
            if (!found) {
                c.failures.push_key("default");
                return c.failures.fail_value(ManifestClass::bad_value, fallback);
            }
        } else if (!is_boolean(c.tree, feature)) {
            return c.failures.fail_value(ManifestClass::wrong_type, feature);
        }
        c.failures.pop();
        member = c.tree.next_sibling(feature);
    }
    return check_member_count(c, section, 256);
}

bool check_dependencies_section(Checker& c, const JsonRef section) noexcept {
    Optional<JsonRef> member = c.tree.first_child(section);
    while (member.present()) {
        const JsonRef dependency = *member.value();
        const TextView name = c.tree.key(dependency);
        c.failures.push_key(name);
        if (!is_name(name)) return c.failures.fail_name(ManifestClass::bad_name, dependency);
        if (!is_object(c.tree, dependency)) return c.failures.fail_value(ManifestClass::wrong_type, dependency);
        if (!check_table(c, dependency, specs(dependency_keys), false)) return false;
        // Exactly one of branch, tag and rev (3.5): none is missing-key
        // (named as the first of the three), two are conflicting-keys at the
        // later of them.
        const Optional<JsonRef> branch = member_of(c.tree, dependency, "branch");
        const Optional<JsonRef> rev = member_of(c.tree, dependency, "rev");
        const Optional<JsonRef> tag = member_of(c.tree, dependency, "tag");
        const u32 pins = (branch.present() ? 1u : 0u) + (rev.present() ? 1u : 0u) + (tag.present() ? 1u : 0u);
        if (pins == 0) return c.failures.fail_missing(dependency, "branch", false);
        if (pins > 1) {
            Optional<JsonRef> second = c.tree.first_child(dependency);
            u32 seen = 0;
            while (second.present()) {
                const TextView key = c.tree.key(*second.value());
                const bool pin = key == TextView("branch") || key == TextView("rev") || key == TextView("tag");
                if (pin) {
                    seen = seen + 1;
                    if (seen == 2) {
                        c.failures.push_key(key);
                        return c.failures.fail_name(ManifestClass::conflicting_keys, *second.value());
                    }
                }
                second = c.tree.next_sibling(*second.value());
            }
        }
        c.failures.pop();
        member = c.tree.next_sibling(dependency);
    }
    return check_member_count(c, section, 256);
}

bool check_array_section(Checker& c, const JsonRef section, const TextView name) noexcept {
    Optional<JsonRef> element = c.tree.first_child(section);
    u32 index = 0;
    while (element.present()) {
        const JsonRef table = *element.value();
        c.failures.push_index(index);
        bool passed = true;
        if (name == TextView("target")) {
            passed = check_target(c, table);
        } else if (name == TextView("profile")) {
            passed = check_table(c, table, specs(profile_keys), false);
        } else {
            passed = check_table(c, table, specs(install_keys), false);
        }
        if (!passed) return false;
        c.failures.pop();
        element = c.tree.next_sibling(table);
        index = index + 1;
    }
    return true;
}

bool check_section(Checker& c, const JsonRef section, const TextView name) noexcept {
    if (name == TextView("package")) return check_table(c, section, specs(package_keys), true);
    if (name == TextView("workspace")) {
        if (!check_table(c, section, specs(workspace_keys), false)) return false;
        const Optional<JsonRef> members = member_of(c.tree, section, "members");
        if (c.tree.child_count(*members.value()) > 256) {
            const Optional<JsonRef> entry = c.tree.element(*members.value(), 256);
            return fail_entry(c, ManifestClass::count_limit, "members", 256, *entry.value());
        }
        return true;
    }
    if (name == TextView("features")) return check_features_section(c, section);
    if (name == TextView("dependencies")) return check_dependencies_section(c, section);
    return check_array_section(c, section, name);
}

const SectionSpec* section_spec(const TextView name) noexcept {
    for (usize i = 0; i < sizeof(section_specs) / sizeof(section_specs[0]); ++i) {
        if (section_specs[i].name == name) return &section_specs[i];
    }
    return nullptr;
}

// Steps 0.1 and 0.2: which of package and workspace, and package.kind.
bool check_root_kind(Checker& c) noexcept {
    const JsonRef root = c.tree.root();
    const Optional<JsonRef> package = member_of(c.tree, root, "package");
    const Optional<JsonRef> workspace = member_of(c.tree, root, "workspace");
    if (!package.present() && !workspace.present()) {
        c.failures.push_key("package");
        return c.failures.fail_at(ManifestClass::missing_key, root_position);
    }
    if (package.present() && workspace.present()) {
        const JsonPosition p = value_position(c.tree, *package.value());
        const JsonPosition w = value_position(c.tree, *workspace.value());
        const bool package_later = p.byte_offset > w.byte_offset;
        const JsonRef later = package_later ? *package.value() : *workspace.value();
        c.failures.push_key(package_later ? TextView("package") : TextView("workspace"));
        return c.failures.fail_value(ManifestClass::conflicting_keys, later);
    }
    if (workspace.present()) {
        c.kind = ManifestKind::workspace;
        return true;
    }
    c.kind = ManifestKind::package;
    const JsonRef table = *package.value();
    if (!is_object(c.tree, table)) return true; // step 1 reports the form
    const Optional<JsonRef> kind = member_of(c.tree, table, "kind");
    const Optional<JsonRef> name = member_of(c.tree, table, "name");
    if (name.present()) c.package_name = string_of(c.tree, *name.value());
    if (!kind.present()) return true;
    c.failures.push_key("package");
    c.failures.push_key("kind");
    const JsonRef value = *kind.value();
    if (!is_string(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
    const TextView text = string_of(c.tree, value);
    if (text == TextView("mir-program")) {
        c.kind = ManifestKind::mir_program;
    } else if (text != TextView("package")) {
        return c.failures.fail_value(ManifestClass::bad_value, value);
    }
    c.failures.pop();
    c.failures.pop();
    return true;
}

// Step 1, then step 2 over each section, then the root's counts.
bool check_root(Checker& c) noexcept {
    const JsonRef root = c.tree.root();
    Optional<JsonRef> member = c.tree.first_child(root);
    while (member.present()) {
        const JsonRef section = *member.value();
        const TextView name = c.tree.key(section);
        member = c.tree.next_sibling(section);
        if (name == TextView("format")) continue;
        c.failures.push_key(name);
        const SectionSpec* spec = section_spec(name);
        const bool workspace_section =
            name == TextView("workspace") || name == TextView("profile") || name == TextView("format");
        // A root section's position is its header's first `[` (1.6), the
        // position of the section's value.
        if (spec == nullptr || (c.kind == ManifestKind::workspace && !workspace_section)) {
            return c.failures.fail_value(ManifestClass::unknown_section, section);
        }
        if (((*spec).admits & kind_bit(c)) == 0) {
            return c.failures.fail_value(ManifestClass::mir_program_forbids, section);
        }
        const bool table = is_object(c.tree, section);
        if (((*spec).form == SectionForm::table) != table) return c.failures.fail_value(ManifestClass::wrong_type, section);
        c.failures.pop();
    }
    member = c.tree.first_child(root);
    while (member.present()) {
        const JsonRef section = *member.value();
        const TextView name = c.tree.key(section);
        member = c.tree.next_sibling(section);
        if (name == TextView("format")) continue;
        c.failures.push_key(name);
        if (!check_section(c, section, name)) return false;
        c.failures.pop();
    }
    const Optional<JsonRef> targets = member_of(c.tree, root, "target");
    if (targets.present() && c.tree.child_count(*targets.value()) > 4096) {
        const Optional<JsonRef> entry = c.tree.element(*targets.value(), 4096);
        c.failures.push_key("target");
        c.failures.push_index(4096);
        return c.failures.fail_value(ManifestClass::count_limit, *entry.value());
    }
    const Optional<JsonRef> profiles = member_of(c.tree, root, "profile");
    if (profiles.present() && c.tree.child_count(*profiles.value()) > 64) {
        const Optional<JsonRef> entry = c.tree.element(*profiles.value(), 64);
        c.failures.push_key("profile");
        c.failures.push_index(64);
        return c.failures.fail_value(ManifestClass::count_limit, *entry.value());
    }
    return true;
}

// ===========================================================================
// P1, the package-wide checks.

struct TargetInfo final {
    JsonRef node{};
    TargetKind kind{TargetKind::unknown};
    TextView name{};
};

struct FeatureInfo final {
    JsonRef node{}; // the feature's value: a boolean, or the enumerated table
    bool enumerated{false};
};

constexpr u32 no_owner = 0xffffffffu;

struct Package final {
    Checker& c;
    stxlib::Vector<TargetInfo> targets{};
    stxlib::HashTextIndex target_names{}; // slot = target index (no erasure)
    stxlib::Vector<FeatureInfo> features{};
    stxlib::HashTextIndex feature_names{}; // slot = feature index
    stxlib::Vector<u32> owners{};          // per target: the owner of a generate step
};

bool refused(const stxlib::HashInserted inserted) noexcept { return inserted.outcome == stxlib::HashInsertion::refused; }

bool fault_memory(Checker& c) noexcept { return c.failures.fault(stxlib::ErrorKind::out_of_memory); }

bool collect_targets(Package& p) noexcept {
    const Optional<JsonRef> targets = member_of(p.c.tree, p.c.tree.root(), "target");
    if (!targets.present()) return true;
    Optional<JsonRef> element = p.c.tree.first_child(*targets.value());
    while (element.present()) {
        const JsonRef node = *element.value();
        TargetInfo info{};
        info.node = node;
        info.kind = target_kind_of(string_of(p.c.tree, *member_of(p.c.tree, node, "kind").value()));
        info.name = string_of(p.c.tree, *member_of(p.c.tree, node, "name").value());
        if (p.targets.push(static_cast<TargetInfo&&>(info)).failed()) return fault_memory(p.c);
        u32 none = no_owner;
        if (p.owners.push(static_cast<u32&&>(none)).failed()) return fault_memory(p.c);
        element = p.c.tree.next_sibling(node);
    }
    return true;
}

bool collect_features(Package& p) noexcept {
    const Optional<JsonRef> features = member_of(p.c.tree, p.c.tree.root(), "features");
    if (!features.present()) return true;
    Optional<JsonRef> member = p.c.tree.first_child(*features.value());
    while (member.present()) {
        const JsonRef node = *member.value();
        FeatureInfo info{};
        info.node = node;
        info.enumerated = is_object(p.c.tree, node);
        if (refused(p.feature_names.insert(p.c.tree.key(node)))) return fault_memory(p.c);
        if (p.features.push(static_cast<FeatureInfo&&>(info)).failed()) return fault_memory(p.c);
        member = p.c.tree.next_sibling(node);
    }
    return true;
}

// Step 1: target names, then profile names.
bool check_duplicate_names(Package& p) noexcept {
    for (usize i = 0; i < p.targets.count(); ++i) {
        const stxlib::HashInserted inserted = p.target_names.insert(p.targets[i].name);
        if (refused(inserted)) return fault_memory(p.c);
        if (inserted.outcome == stxlib::HashInsertion::present) {
            p.c.failures.push_key("target");
            p.c.failures.push_index(static_cast<u32>(i));
            p.c.failures.push_key("name");
            return p.c.failures.fail_value(ManifestClass::duplicate_name,
                                           *member_of(p.c.tree, p.targets[i].node, "name").value());
        }
    }
    const Optional<JsonRef> profiles = member_of(p.c.tree, p.c.tree.root(), "profile");
    if (!profiles.present()) return true;
    stxlib::HashTextIndex names{};
    Optional<JsonRef> element = p.c.tree.first_child(*profiles.value());
    u32 index = 0;
    while (element.present()) {
        const JsonRef name = *member_of(p.c.tree, *element.value(), "name").value();
        const stxlib::HashInserted inserted = names.insert(string_of(p.c.tree, name));
        if (refused(inserted)) return fault_memory(p.c);
        if (inserted.outcome == stxlib::HashInsertion::present) {
            p.c.failures.push_key("profile");
            p.c.failures.push_index(index);
            p.c.failures.push_key("name");
            return p.c.failures.fail_value(ManifestClass::duplicate_name, name);
        }
        element = p.c.tree.next_sibling(*element.value());
        index = index + 1;
    }
    return true;
}

// A target's index by name, or no_owner.
u32 target_index(const Package& p, const TextView name) noexcept {
    const stxlib::HashSlot slot = p.target_names.find(name);
    if (!slot.found) return no_owner;
    return slot.slot;
}

// A same-package reference from target `user` (references class of step 2):
// `admits` says which kinds it may name.
bool check_reference(Package& p, const u32 user, const JsonRef value, const bool library, const bool tool,
                     const bool executable) noexcept {
    Checker& c = p.c;
    const TextView text = string_of(c.tree, value);
    if (text == TextView("@epochs")) return true;
    const ReferenceParts parts = split_reference(text);
    if (!parts.qualifier.empty()) {
        if (parts.qualifier == c.package_name) return c.failures.fail_value(ManifestClass::qualified_own_package, value);
        return true; // another package or program, or stxlib: layer 3
    }
    const u32 index = target_index(p, parts.name);
    if (index == no_owner) return c.failures.fail_value(ManifestClass::unknown_reference, value);
    if (index == user) return c.failures.fail_value(ManifestClass::self_reference, value);
    if (index > user) return c.failures.fail_value(ManifestClass::declared_later, value);
    const TargetKind kind = p.targets[index].kind;
    const bool admitted = (library && kind == TargetKind::library) || (tool && kind == TargetKind::tool) ||
                          (executable && kind == TargetKind::executable);
    if (!admitted) return c.failures.fail_value(ManifestClass::wrong_kind, value);
    return true;
}

// The features of a `when` (unknown-feature; a value of the wrong type or
// outside the feature's values is bad-condition here, where the
// declaration is known).
bool check_when_features(Package& p, const JsonRef when) noexcept {
    Checker& c = p.c;
    const Optional<JsonRef> features = member_of(c.tree, when, "features");
    if (!features.present()) return true;
    c.failures.push_key("when");
    c.failures.push_key("features");
    Optional<JsonRef> member = c.tree.first_child(*features.value());
    while (member.present()) {
        const JsonRef condition = *member.value();
        const TextView name = c.tree.key(condition);
        c.failures.push_key(name);
        const stxlib::HashSlot slot = p.feature_names.find(name);
        if (!slot.found) return c.failures.fail_name(ManifestClass::unknown_feature, condition);
        const FeatureInfo& feature = p.features[slot.slot];
        if (!feature.enumerated) {
            if (!is_boolean(c.tree, condition)) return c.failures.fail_value(ManifestClass::bad_condition, condition);
        } else {
            if (is_boolean(c.tree, condition)) return c.failures.fail_value(ManifestClass::bad_condition, condition);
            const JsonRef values = *member_of(c.tree, feature.node, "values").value();
            const bool single = is_string(c.tree, condition);
            Optional<JsonRef> item = single ? Optional<JsonRef>::of(condition) : c.tree.first_child(condition);
            while (item.present()) {
                const TextView wanted = string_of(c.tree, *item.value());
                bool declared = false;
                Optional<JsonRef> value = c.tree.first_child(values);
                while (value.present()) {
                    if (string_of(c.tree, *value.value()) == wanted) declared = true;
                    value = c.tree.next_sibling(*value.value());
                }
                if (!declared) return c.failures.fail_value(ManifestClass::bad_condition, *item.value());
                if (single) break;
                item = c.tree.next_sibling(*item.value());
            }
        }
        c.failures.pop();
        member = c.tree.next_sibling(condition);
    }
    c.failures.pop();
    c.failures.pop();
    return true;
}

bool check_entry_when(Package& p, const JsonRef entry) noexcept {
    if (!is_object(p.c.tree, entry)) return true;
    const Optional<JsonRef> when = member_of(p.c.tree, entry, "when");
    if (!when.present()) return true;
    return check_when_features(p, *when.value());
}

// A `generated` or `fragment` entry naming a step (unknown-step,
// declared-later), its `output` among the step's outputs; a whole-step
// entry gives the step its owner (step-owned-twice).
bool check_step_entry(Package& p, const u32 user, const JsonRef entry, const bool owns) noexcept {
    Checker& c = p.c;
    TextView step_key = "generated";
    Optional<JsonRef> step = member_of(c.tree, entry, step_key);
    if (!step.present()) {
        step_key = "fragment";
        step = member_of(c.tree, entry, step_key);
    }
    if (!step.present()) return true;
    const JsonRef name = *step.value();
    const u32 index = target_index(p, string_of(c.tree, name));
    if (index != no_owner && p.targets[index].kind == TargetKind::generate && index >= user) {
        c.failures.push_key(step_key);
        return c.failures.fail_value(ManifestClass::declared_later, name);
    }
    if (index == no_owner || p.targets[index].kind != TargetKind::generate) {
        c.failures.push_key(step_key);
        return c.failures.fail_value(ManifestClass::unknown_step, name);
    }
    const Optional<JsonRef> output = member_of(c.tree, entry, "output");
    if (output.present()) {
        const TextView wanted = string_of(c.tree, *output.value());
        const JsonRef outputs = *member_of(c.tree, p.targets[index].node, "outputs").value();
        bool found = false;
        Optional<JsonRef> element = c.tree.first_child(outputs);
        while (element.present()) {
            const JsonRef declared = *element.value();
            const JsonRef declared_name =
                is_string(c.tree, declared) ? declared : *member_of(c.tree, declared, "name").value();
            if (string_of(c.tree, declared_name) == wanted) found = true;
            element = c.tree.next_sibling(declared);
        }
        if (!found) {
            c.failures.push_key("output");
            return c.failures.fail_value(ManifestClass::unknown_step, *output.value());
        }
    }
    if (owns) {
        if (p.owners[index] != no_owner) return c.failures.fail_value(ManifestClass::step_owned_twice, entry);
        p.owners[index] = user;
    }
    return true;
}

bool check_entry_list(Package& p, const u32 user, const JsonRef target, const TextView key) noexcept {
    Checker& c = p.c;
    const Optional<JsonRef> list = member_of(c.tree, target, key);
    if (!list.present()) return true;
    c.failures.push_key(key);
    const bool uses = key == TextView("uses");
    const bool sources = key == TextView("sources");
    Optional<JsonRef> element = c.tree.first_child(*list.value());
    u32 index = 0;
    while (element.present()) {
        const JsonRef entry = *element.value();
        c.failures.push_index(index);
        if (uses) {
            const JsonRef reference = is_string(c.tree, entry) ? entry : *member_of(c.tree, entry, "ref").value();
            if (!is_string(c.tree, entry)) c.failures.push_key("ref");
            if (!check_reference(p, user, reference, true, false, false)) return false;
            const TextView text = string_of(c.tree, reference);
            Optional<JsonRef> earlier = c.tree.first_child(*list.value());
            while (earlier.present() && !(*earlier.value() == entry)) {
                const JsonRef other =
                    is_string(c.tree, *earlier.value()) ? *earlier.value() : *member_of(c.tree, *earlier.value(), "ref").value();
                if (string_of(c.tree, other) == text) return c.failures.fail_value(ManifestClass::duplicate_reference, reference);
                earlier = c.tree.next_sibling(*earlier.value());
            }
            if (!is_string(c.tree, entry)) c.failures.pop();
        }
        if (!check_entry_when(p, entry)) return false;
        if (is_object(c.tree, entry)) {
            const bool whole = sources && member_of(c.tree, entry, "generated").present() &&
                               !member_of(c.tree, entry, "output").present();
            if (!check_step_entry(p, user, entry, whole)) return false;
        }
        c.failures.pop();
        element = c.tree.next_sibling(entry);
        index = index + 1;
    }
    c.failures.pop();
    return true;
}

// Step 2 for one target: its keys in canonical order.
bool check_target_references(Package& p, const u32 user) noexcept {
    Checker& c = p.c;
    const TargetInfo& info = p.targets[user];
    const View<KeySpec> keys = target_specs(info.kind);
    c.failures.push_key("target");
    c.failures.push_index(user);
    for (usize k = 0; k < keys.count(); ++k) {
        const TextView key = keys[k].name;
        const Optional<JsonRef> member = member_of(c.tree, info.node, key);
        if (!member.present()) continue;
        const JsonRef value = *member.value();
        if (key == TextView("program")) {
            c.failures.push_key(key);
            if (!check_reference(p, user, value, false, true, true)) return false;
            c.failures.pop();
        } else if (key == TextView("tool")) {
            c.failures.push_key(key);
            if (!check_reference(p, user, value, false, true, false)) return false;
            c.failures.pop();
        } else if (key == TextView("when")) {
            if (!check_when_features(p, value)) return false;
        } else if (key == TextView("exports")) {
            c.failures.push_key(key);
            if (is_object(c.tree, value) && !check_step_entry(p, user, value, false)) return false;
            c.failures.pop();
        } else if (key == TextView("runs")) {
            c.failures.push_key(key);
            Optional<JsonRef> run = c.tree.first_child(value);
            u32 index = 0;
            while (run.present()) {
                c.failures.push_index(index);
                if (!check_entry_when(p, *run.value())) return false;
                c.failures.pop();
                run = c.tree.next_sibling(*run.value());
                index = index + 1;
            }
            c.failures.pop();
        } else if (is_array(c.tree, value) && key != TextView("args") && key != TextView("outputs") &&
                   key != TextView("headers") && key != TextView("internal_headers")) {
            if (!check_entry_list(p, user, info.node, key)) return false;
        }
    }
    c.failures.pop();
    c.failures.pop();
    return true;
}

bool check_profile_features(Package& p, const JsonRef profile) noexcept {
    Checker& c = p.c;
    const Optional<JsonRef> features = member_of(c.tree, profile, "features");
    if (!features.present()) return true;
    c.failures.push_key("features");
    Optional<JsonRef> member = c.tree.first_child(*features.value());
    while (member.present()) {
        const JsonRef assigned = *member.value();
        const TextView name = c.tree.key(assigned);
        c.failures.push_key(name);
        const stxlib::HashSlot slot = p.feature_names.find(name);
        if (!slot.found) return c.failures.fail_name(ManifestClass::unknown_feature, assigned);
        const FeatureInfo& feature = p.features[slot.slot];
        if (feature.enumerated != is_string(c.tree, assigned)) {
            return c.failures.fail_value(ManifestClass::bad_value, assigned);
        }
        if (feature.enumerated) {
            const JsonRef values = *member_of(c.tree, feature.node, "values").value();
            bool declared = false;
            Optional<JsonRef> value = c.tree.first_child(values);
            while (value.present()) {
                if (string_of(c.tree, *value.value()) == string_of(c.tree, assigned)) declared = true;
                value = c.tree.next_sibling(*value.value());
            }
            if (!declared) return c.failures.fail_value(ManifestClass::bad_value, assigned);
        }
        c.failures.pop();
        member = c.tree.next_sibling(assigned);
    }
    c.failures.pop();
    return true;
}

bool check_references(Package& p) noexcept {
    Checker& c = p.c;
    const JsonRef root = c.tree.root();
    const Optional<JsonRef> profiles = member_of(c.tree, root, "profile");
    if (profiles.present()) {
        c.failures.push_key("profile");
        Optional<JsonRef> element = c.tree.first_child(*profiles.value());
        u32 index = 0;
        while (element.present()) {
            c.failures.push_index(index);
            if (!check_profile_features(p, *element.value())) return false;
            c.failures.pop();
            element = c.tree.next_sibling(*element.value());
            index = index + 1;
        }
        c.failures.pop();
    }
    const Optional<JsonRef> dependencies = member_of(c.tree, root, "dependencies");
    if (dependencies.present()) {
        c.failures.push_key("dependencies");
        Optional<JsonRef> member = c.tree.first_child(*dependencies.value());
        while (member.present()) {
            c.failures.push_key(c.tree.key(*member.value()));
            if (!check_entry_when(p, *member.value())) return false;
            c.failures.pop();
            member = c.tree.next_sibling(*member.value());
        }
        c.failures.pop();
    }
    for (usize i = 0; i < p.targets.count(); ++i) {
        if (!check_target_references(p, static_cast<u32>(i))) return false;
    }
    const Optional<JsonRef> installs = member_of(c.tree, root, "install");
    if (installs.present()) {
        c.failures.push_key("install");
        Optional<JsonRef> element = c.tree.first_child(*installs.value());
        u32 index = 0;
        const u32 after_every_target = static_cast<u32>(p.targets.count());
        while (element.present()) {
            const JsonRef install = *element.value();
            c.failures.push_index(index);
            const JsonRef files = *member_of(c.tree, install, "files").value();
            c.failures.push_key("files");
            Optional<JsonRef> entry = c.tree.first_child(files);
            u32 at = 0;
            while (entry.present()) {
                c.failures.push_index(at);
                if (is_object(c.tree, *entry.value()) &&
                    !check_step_entry(p, after_every_target, *entry.value(), false)) {
                    return false;
                }
                c.failures.pop();
                entry = c.tree.next_sibling(*entry.value());
                at = at + 1;
            }
            c.failures.pop();
            if (!check_entry_when(p, install)) return false;
            c.failures.pop();
            element = c.tree.next_sibling(install);
            index = index + 1;
        }
        c.failures.pop();
    }
    return true;
}

// --- step 3 ------------------------------------------------------------------

bool role_needs_owner(const TextView role) noexcept {
    const bool needs = role == TextView("source") || role == TextView("header") || role == TextView("private") ||
                       role == TextView("archive");
    return needs;
}

TextView output_name(const Checker& c, const JsonRef output) noexcept {
    if (is_string(c.tree, output)) return string_of(c.tree, output);
    return string_of(c.tree, *member_of(c.tree, output, "name").value());
}

TextView output_role(const Checker& c, const JsonRef output) noexcept {
    if (!is_string(c.tree, output)) {
        const Optional<JsonRef> role = member_of(c.tree, output, "role");
        if (role.present()) return string_of(c.tree, *role.value());
    }
    return role_by_extension(output_name(c, output));
}

// The literal path of a path entry, or none for a tree or another form.
Optional<JsonRef> literal_path(const Checker& c, const JsonRef entry) noexcept {
    if (is_string(c.tree, entry)) return Optional<JsonRef>::of(entry);
    return member_of(c.tree, entry, "path");
}

// The literal public (below include/) and internal (below src/) header
// include names of every library of the package.
bool collect_header_names(Package& p, stxlib::HashTextIndex& names) noexcept {
    Checker& c = p.c;
    for (usize i = 0; i < p.targets.count(); ++i) {
        if (p.targets[i].kind != TargetKind::library) continue;
        const TextView keys[] = {"headers", "internal_headers"};
        const usize cut[] = {8, 4}; // "include/", "src/"
        for (usize k = 0; k < 2; ++k) {
            const Optional<JsonRef> list = member_of(c.tree, p.targets[i].node, keys[k]);
            if (!list.present()) continue;
            Optional<JsonRef> element = c.tree.first_child(*list.value());
            while (element.present()) {
                const Optional<JsonRef> path = literal_path(c, *element.value());
                if (path.present()) {
                    const TextView text = string_of(c.tree, *path.value());
                    const TextView name = sub_text(text, cut[k], text.count() - cut[k]);
                    if (refused(names.insert(name))) return fault_memory(c);
                }
                element = c.tree.next_sibling(*element.value());
            }
        }
    }
    return true;
}

bool append_text(stxlib::Utf8String& text, const TextView piece) noexcept { return text.append(piece).succeeded(); }

bool check_steps(Package& p) noexcept {
    Checker& c = p.c;
    stxlib::HashTextIndex header_names{};
    if (!collect_header_names(p, header_names)) return false;
    stxlib::HashTextIndex outputs_seen{};
    for (usize i = 0; i < p.targets.count(); ++i) {
        if (p.targets[i].kind != TargetKind::generate) continue;
        const u32 step = static_cast<u32>(i);
        const JsonRef node = p.targets[i].node;
        const JsonRef outputs = *member_of(c.tree, node, "outputs").value();
        const u32 owner = p.owners[i];
        c.failures.push_key("target");
        c.failures.push_index(step);
        if (in_program_kind(c) && (owner == no_owner || p.targets[owner].kind != TargetKind::library)) {
            return c.failures.fail_value(ManifestClass::unowned_output, node);
        }
        c.failures.push_key("outputs");
        if (owner == no_owner) {
            Optional<JsonRef> element = c.tree.first_child(outputs);
            u32 index = 0;
            while (element.present()) {
                if (role_needs_owner(output_role(c, *element.value()))) {
                    c.failures.push_index(index);
                    return c.failures.fail_value(ManifestClass::unowned_output, *element.value());
                }
                element = c.tree.next_sibling(*element.value());
                index = index + 1;
            }
        }
        Optional<JsonRef> element = c.tree.first_child(outputs);
        u32 index = 0;
        while (element.present()) {
            const stxlib::HashInserted inserted = outputs_seen.insert(output_name(c, *element.value()));
            if (refused(inserted)) return fault_memory(c);
            if (inserted.outcome == stxlib::HashInsertion::present) {
                c.failures.push_index(index);
                return c.failures.fail_value(ManifestClass::duplicate_output, *element.value());
            }
            element = c.tree.next_sibling(*element.value());
            index = index + 1;
        }
        element = c.tree.first_child(outputs);
        index = 0;
        while (element.present()) {
            if (output_role(c, *element.value()) == TextView("header") && owner != no_owner) {
                // <prefix>/<output> (3.10)
                stxlib::Utf8String include{};
                bool built = true;
                if (in_program_kind(c)) {
                    built = append_text(include, "mir/") && append_text(include, c.package_name);
                } else if (p.targets[owner].name == c.package_name) {
                    built = append_text(include, c.package_name);
                } else {
                    built = append_text(include, c.package_name) && append_text(include, "/") &&
                            append_text(include, p.targets[owner].name);
                }
                built = built && append_text(include, "/") && append_text(include, output_name(c, *element.value()));
                if (!built) return fault_memory(c);
                if (header_names.contains(include.view())) {
                    c.failures.push_index(index);
                    return c.failures.fail_value(ManifestClass::include_name_collision, *element.value());
                }
            }
            element = c.tree.next_sibling(*element.value());
            index = index + 1;
        }
        c.failures.pop();
        c.failures.pop();
        c.failures.pop();
    }
    return true;
}

// Two libraries with system headers in one closure on every request (3.8):
// some target reaches both through unconditioned same-package uses, and
// neither library has a `when`. reach[t] says whether target t's closure
// holds library `library`; uses name only earlier targets, so one pass in
// array order fills it.
bool unconditioned_use(const Checker& c, const JsonRef entry) noexcept {
    if (is_string(c.tree, entry)) return true;
    return !member_of(c.tree, entry, "when").present();
}

bool fill_reach(Package& p, const u32 library, stxlib::Vector<u8>& reach) noexcept {
    Checker& c = p.c;
    reach.clear();
    for (usize t = 0; t < p.targets.count(); ++t) {
        u8 reached = static_cast<u8>(t == library ? 1 : 0);
        const Optional<JsonRef> uses = member_of(c.tree, p.targets[t].node, "uses");
        if (reached == 0 && uses.present()) {
            Optional<JsonRef> element = c.tree.first_child(*uses.value());
            while (element.present()) {
                const JsonRef entry = *element.value();
                if (unconditioned_use(c, entry)) {
                    const JsonRef reference = is_string(c.tree, entry) ? entry : *member_of(c.tree, entry, "ref").value();
                    const ReferenceParts parts = split_reference(string_of(c.tree, reference));
                    const u32 used = parts.qualifier.empty() ? target_index(p, parts.name) : no_owner;
                    if (used != no_owner && used < t && reach[used] != 0) reached = static_cast<u8>(1);
                }
                element = c.tree.next_sibling(entry);
            }
        }
        if (reach.push(static_cast<u8&&>(reached)).failed()) return fault_memory(c);
    }
    return true;
}

TextView system_place(const Checker& c, const JsonRef system) noexcept {
    const Optional<JsonRef> place = member_of(c.tree, system, "place");
    if (!place.present()) return TextView("first");
    return string_of(c.tree, *place.value());
}

bool check_system_collisions(Package& p) noexcept {
    Checker& c = p.c;
    stxlib::Vector<u32> libraries{};
    for (usize i = 0; i < p.targets.count(); ++i) {
        const JsonRef node = p.targets[i].node;
        if (p.targets[i].kind != TargetKind::library) continue;
        if (!member_of(c.tree, node, "system_headers").present()) continue;
        if (member_of(c.tree, node, "when").present()) continue;
        u32 index = static_cast<u32>(i);
        if (libraries.push(static_cast<u32&&>(index)).failed()) return fault_memory(c);
    }
    stxlib::Vector<u8> reach_a{};
    stxlib::Vector<u8> reach_b{};
    for (usize b = 1; b < libraries.count(); ++b) {
        const JsonRef later = p.targets[libraries[b]].node;
        const JsonRef later_system = *member_of(c.tree, later, "system_headers").value();
        if (!fill_reach(p, libraries[b], reach_b)) return false;
        const TextView later_directory = string_of(c.tree, *member_of(c.tree, later_system, "directory").value());
        const JsonRef later_files = *member_of(c.tree, later_system, "files").value();
        for (usize a = 0; a < b; ++a) {
            const JsonRef earlier = p.targets[libraries[a]].node;
            const JsonRef earlier_system = *member_of(c.tree, earlier, "system_headers").value();
            if (system_place(c, earlier_system) != system_place(c, later_system)) continue;
            if (!fill_reach(p, libraries[a], reach_a)) return false;
            bool together = false;
            for (usize t = 0; t < p.targets.count(); ++t) {
                if (reach_a[t] != 0 && reach_b[t] != 0) together = true;
            }
            if (!together) continue;
            const TextView earlier_directory =
                string_of(c.tree, *member_of(c.tree, earlier_system, "directory").value());
            const JsonRef earlier_files = *member_of(c.tree, earlier_system, "files").value();
            Optional<JsonRef> entry = c.tree.first_child(later_files);
            u32 index = 0;
            while (entry.present()) {
                const Optional<JsonRef> path = literal_path(c, *entry.value());
                if (path.present()) {
                    const TextView text = string_of(c.tree, *path.value());
                    const TextView name = sub_text(text, later_directory.count() + 1,
                                                   text.count() - later_directory.count() - 1);
                    Optional<JsonRef> other = c.tree.first_child(earlier_files);
                    while (other.present()) {
                        const Optional<JsonRef> other_path = literal_path(c, *other.value());
                        if (other_path.present()) {
                            const TextView other_text = string_of(c.tree, *other_path.value());
                            const TextView other_name = sub_text(other_text, earlier_directory.count() + 1,
                                                                 other_text.count() - earlier_directory.count() - 1);
                            if (other_name == name) {
                                c.failures.push_key("target");
                                c.failures.push_index(libraries[b]);
                                c.failures.push_key("system_headers");
                                c.failures.push_key("files");
                                c.failures.push_index(index);
                                return c.failures.fail_value(ManifestClass::include_name_collision, *path.value());
                            }
                        }
                        other = c.tree.next_sibling(*other.value());
                    }
                }
                entry = c.tree.next_sibling(*entry.value());
                index = index + 1;
            }
        }
    }
    return true;
}

// --- step 4 ------------------------------------------------------------------

constexpr usize path_bytes = 1024;

// The ASCII fold of a path into `buffer`, as text.
TextView fold_path(const TextView path, char (&buffer)[path_bytes]) noexcept {
    const usize count = path.count() < path_bytes ? path.count() : path_bytes;
    for (usize i = 0; i < count; ++i) buffer[i] = stxlib::ascii_lower(path.data()[i]);
    const stxlib::OperationResult<TextView> folded = stxlib::validate_utf8(buffer, count);
    const TextView* text = folded.value();
    if (text == nullptr) return TextView();
    return *text;
}

struct PathSeen final {
    stxlib::HashTextIndex exact{};
    stxlib::HashTextIndex folded{};
};

bool check_literal_path(Package& p, PathSeen& seen, const JsonRef path) noexcept {
    Checker& c = p.c;
    const TextView text = string_of(c.tree, path);
    char buffer[path_bytes]{};
    const TextView folded = fold_path(text, buffer);
    const stxlib::HashInserted exact = seen.exact.insert(text);
    if (refused(exact)) return fault_memory(c);
    if (exact.outcome == stxlib::HashInsertion::present) return c.failures.fail_value(ManifestClass::duplicate_path, path);
    const stxlib::HashInserted fold = seen.folded.insert(folded);
    if (refused(fold)) return fault_memory(c);
    if (fold.outcome == stxlib::HashInsertion::present) {
        return c.failures.fail_value(ManifestClass::path_case_collision, path);
    }
    return true;
}

// One written tree entry, for the overlap check of 3.6.
struct WrittenTree final {
    JsonRef path{};
    bool system{false};
    u32 target{0};
    TextView key{};
    u32 index{0};
};

bool check_list_paths(Package& p, PathSeen& seen, const JsonRef list, const TextView key, const u32 target,
                      const bool system, stxlib::Vector<WrittenTree>& trees) noexcept {
    Checker& c = p.c;
    Optional<JsonRef> element = c.tree.first_child(list);
    u32 index = 0;
    c.failures.push_key(key);
    while (element.present()) {
        const JsonRef entry = *element.value();
        c.failures.push_index(index);
        const Optional<JsonRef> path = literal_path(c, entry);
        if (path.present() && !check_literal_path(p, seen, *path.value())) return false;
        const bool tree_list = key == TextView("sources") || key == TextView("headers") ||
                               key == TextView("internal_headers") || system;
        if (tree_list && entry_is_tree(c, entry)) {
            WrittenTree written{};
            written.path = *member_of(c.tree, entry, "tree").value();
            written.system = system;
            written.target = target;
            written.key = key;
            written.index = index;
            if (trees.push(static_cast<WrittenTree&&>(written)).failed()) return fault_memory(c);
        }
        c.failures.pop();
        element = c.tree.next_sibling(entry);
        index = index + 1;
    }
    c.failures.pop();
    return true;
}

bool fail_tree(Package& p, const WrittenTree& tree, const ManifestClass error_class) noexcept {
    Checker& c = p.c;
    c.failures.push_key("target");
    c.failures.push_index(tree.target);
    if (tree.system) c.failures.push_key("system_headers");
    c.failures.push_key(tree.key);
    c.failures.push_index(tree.index);
    return c.failures.fail_value(error_class, tree.path);
}

// One step's inputs (3.14, P1 step 4, as ruled): literal paths, trees and
// `{ generated, output }` entries, each compared with every earlier one of
// the same step. An exact repeat, and a tree equal to or nested in another
// tree, are duplicate-path; two that are so only under ASCII case folding
// are path-case-collision; reported at the later. Nothing is compared
// across steps.
enum class InputForm : u8 {
    literal,
    tree,
    generated,
};

struct StepInput final {
    InputForm form{InputForm::literal};
    TextView text{};    // the path, or the step
    TextView output{};  // a generated entry's output
    JsonRef node{};     // where a failure is reported
};

// The class of two inputs that collide; no_collision (a class no input
// collision gives) when they do not.
constexpr ManifestClass no_collision = ManifestClass::bad_value;

ManifestClass input_collision(const StepInput& earlier, const StepInput& later) noexcept {
    if (earlier.form != later.form) return no_collision;
    if (later.form == InputForm::tree) {
        const bool exact = path_at_or_below(later.text, earlier.text) || path_at_or_below(earlier.text, later.text);
        if (exact) return ManifestClass::duplicate_path;
        const bool folded = path_at_or_below_folded(later.text, earlier.text) ||
                            path_at_or_below_folded(earlier.text, later.text);
        if (folded) return ManifestClass::path_case_collision;
        return no_collision;
    }
    const bool exact = later.text == earlier.text && later.output == earlier.output;
    if (exact) return ManifestClass::duplicate_path;
    const bool folded = equal_folded(later.text, earlier.text) && equal_folded(later.output, earlier.output);
    if (folded) return ManifestClass::path_case_collision;
    return no_collision;
}

bool check_step_inputs(Package& p, const JsonRef step) noexcept {
    Checker& c = p.c;
    const Optional<JsonRef> inputs = member_of(c.tree, step, "inputs");
    if (!inputs.present()) return true;
    stxlib::Vector<StepInput> seen{};
    c.failures.push_key("inputs");
    Optional<JsonRef> element = c.tree.first_child(*inputs.value());
    u32 index = 0;
    while (element.present()) {
        const JsonRef entry = *element.value();
        StepInput input{};
        const Optional<JsonRef> path = literal_path(c, entry);
        const Optional<JsonRef> tree = is_string(c.tree, entry) ? Optional<JsonRef>() : member_of(c.tree, entry, "tree");
        const Optional<JsonRef> generated =
            is_string(c.tree, entry) ? Optional<JsonRef>() : member_of(c.tree, entry, "generated");
        if (path.present()) {
            input.form = InputForm::literal;
            input.text = string_of(c.tree, *path.value());
            input.node = *path.value();
        } else if (tree.present()) {
            input.form = InputForm::tree;
            input.text = string_of(c.tree, *tree.value());
            input.node = *tree.value();
        } else if (generated.present()) {
            input.form = InputForm::generated;
            input.text = string_of(c.tree, *generated.value());
            const Optional<JsonRef> output = member_of(c.tree, entry, "output");
            if (output.present()) input.output = string_of(c.tree, *output.value());
            input.node = entry;
        }
        for (usize i = 0; i < seen.count(); ++i) {
            const ManifestClass collision = input_collision(seen[i], input);
            if (collision != no_collision) {
                c.failures.push_index(index);
                return c.failures.fail_value(collision, input.node);
            }
        }
        if (seen.push(static_cast<StepInput&&>(input)).failed()) return fault_memory(c);
        element = c.tree.next_sibling(entry);
        index = index + 1;
    }
    c.failures.pop();
    return true;
}

bool check_paths(Package& p) noexcept {
    Checker& c = p.c;
    PathSeen seen{};
    stxlib::Vector<WrittenTree> trees{};
    const TextView keys[] = {"data", "headers", "internal_headers", "link", "sources"};
    for (usize i = 0; i < p.targets.count(); ++i) {
        const JsonRef node = p.targets[i].node;
        const u32 target = static_cast<u32>(i);
        c.failures.push_key("target");
        c.failures.push_index(target);
        for (usize k = 0; k < 5; ++k) {
            const Optional<JsonRef> list = member_of(c.tree, node, keys[k]);
            if (!list.present()) continue;
            if (!check_list_paths(p, seen, *list.value(), keys[k], target, false, trees)) return false;
        }
        const Optional<JsonRef> system = member_of(c.tree, node, "system_headers");
        if (system.present()) {
            c.failures.push_key("system_headers");
            const JsonRef files = *member_of(c.tree, *system.value(), "files").value();
            if (!check_list_paths(p, seen, files, "files", target, true, trees)) return false;
            c.failures.pop();
        }
        if (p.targets[i].kind == TargetKind::generate && !check_step_inputs(p, node)) return false;
        c.failures.pop();
        c.failures.pop();
    }
    // Written trees: a system tree against a sources, headers or
    // internal_headers tree naming one directory or one inside the other.
    for (usize later = 0; later < trees.count(); ++later) {
        const TextView later_text = string_of(c.tree, trees[later].path);
        for (usize earlier = 0; earlier < later; ++earlier) {
            if (trees[earlier].system == trees[later].system) continue;
            const TextView earlier_text = string_of(c.tree, trees[earlier].path);
            const bool exact = path_at_or_below(later_text, earlier_text) || path_at_or_below(earlier_text, later_text);
            if (exact) return fail_tree(p, trees[later], ManifestClass::duplicate_path);
            const bool folded = path_at_or_below_folded(later_text, earlier_text) ||
                                path_at_or_below_folded(earlier_text, later_text);
            if (folded) return fail_tree(p, trees[later], ManifestClass::path_case_collision);
        }
    }
    return true;
}

bool check_package(Checker& c) noexcept {
    Package p{c};
    if (!collect_targets(p)) return false;
    if (!collect_features(p)) return false;
    if (!check_duplicate_names(p)) return false;
    if (!check_references(p)) return false;
    if (!check_steps(p)) return false;
    if (!check_system_collisions(p)) return false;
    if (!check_paths(p)) return false;
    return true;
}

} // namespace

bool check_manifest_schema(FailureBuilder& failures, ManifestKind& kind) noexcept {
    Checker c{failures, failures.tree(), ManifestKind::package, TextView(), TargetKind::unknown,
              FilePosition::sources, false};
    if (!check_root_kind(c)) return false;
    if (!check_root(c)) return false;
    if (!check_package(c)) return false;
    kind = c.kind;
    return true;
}

// A fragment (6.2): its members data, format, sources and target, in
// document order (bytewise, since the strict parser has read it): data and
// sources map a target name to file entries at that position; target holds
// target elements checked as a package's, without system_headers and
// internal_headers. References, names and splice points are layer 3's.
bool check_fragment_schema(FailureBuilder& failures) noexcept {
    Checker c{failures, failures.tree(), ManifestKind::package, TextView(), TargetKind::unknown,
              FilePosition::sources, true};
    const JsonRef root = c.tree.root();
    Optional<JsonRef> member = c.tree.first_child(root);
    while (member.present()) {
        const JsonRef value = *member.value();
        const TextView name = c.tree.key(value);
        member = c.tree.next_sibling(value);
        c.failures.push_key(name);
        const bool lists = name == TextView("data") || name == TextView("sources");
        if (name == TextView("format")) {
            if (!is_integer(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
            if (integer_of(c.tree, value) != 1) return c.failures.fail_value(ManifestClass::bad_value, value);
        } else if (lists) {
            if (!is_object(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
            Optional<JsonRef> target = c.tree.first_child(value);
            while (target.present()) {
                const JsonRef list = *target.value();
                const TextView target_name = c.tree.key(list);
                c.failures.push_key(target_name);
                if (!is_name(target_name)) return c.failures.fail_name(ManifestClass::bad_name, list);
                const FilePosition position = name == TextView("data") ? FilePosition::data : FilePosition::sources;
                if (!check_file_list(c, list, position)) return false;
                c.failures.pop();
                target = c.tree.next_sibling(list);
            }
        } else if (name == TextView("target")) {
            if (!is_array(c.tree, value)) return c.failures.fail_value(ManifestClass::wrong_type, value);
            Optional<JsonRef> element = c.tree.first_child(value);
            u32 index = 0;
            while (element.present()) {
                const JsonRef table = *element.value();
                c.failures.push_index(index);
                if (!is_object(c.tree, table)) return c.failures.fail_value(ManifestClass::wrong_type, table);
                if (!check_target(c, table)) return false;
                c.failures.pop();
                element = c.tree.next_sibling(table);
                index = index + 1;
            }
        } else {
            return c.failures.fail_name(ManifestClass::unknown_section, value);
        }
        c.failures.pop();
    }
    return true;
}

} // namespace mir::boot
