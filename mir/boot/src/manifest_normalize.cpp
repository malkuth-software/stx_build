// Normalization (MANIFEST.md 2.5): N1 shorthands expand, N2 defaults fill,
// N3 condition sets take vocabulary order, N4 the canonical bytes are
// written through a JsonWriter in canonical mode (R18) with a byte limit of
// 16,777,216. It runs only on a plain tree that passed the schema layer, so
// it checks nothing the schema layer checks.
//
// Member order: an object whose keys the schema fixes is written by an
// emitter that names its keys in bytewise order (the order of the schema's
// key tables); an object whose keys the author names (dependencies,
// features, env, a profile's features and dependencies, a when's features)
// is walked through an OrderedTextIndex of its keys. The writer refuses a
// key out of order, so a fault here cannot make a document that is not
// canonical. N3 walks the slot's vocabulary in order and writes each value
// the set holds, so nothing is sorted.
//
// Also here: the reader's entry points, and the plain-tree writer, which
// walks any document over an explicit stack of at most 10 frames.

#include "manifest_internal.hpp"

#include "stxlib/ordered_map.hpp"

namespace mir::boot {

namespace {

struct Normalizer final {
    const JsonDocument& tree;
    stxlib::JsonWriter& w;
    ManifestKind kind;
    TextView package_name;
    Optional<JsonRef> features; // the root's [features], for enumerated conditions
    bool memory_failed;
};

bool program(const Normalizer& n) noexcept { return n.kind == ManifestKind::mir_program; }

Optional<JsonRef> member(const Normalizer& n, const JsonRef object, const TextView name) noexcept {
    return member_of(n.tree, object, name);
}

void write_string_member(Normalizer& n, const TextView key, const TextView value) noexcept {
    n.w.key(key);
    n.w.string(value);
}

void write_empty_array(Normalizer& n, const TextView key) noexcept {
    n.w.key(key);
    n.w.begin_array();
    n.w.end_array();
}

void write_empty_object(Normalizer& n, const TextView key) noexcept {
    n.w.key(key);
    n.w.begin_object();
    n.w.end_object();
}

// A scalar of the plain tree, as it is (strings, booleans, integers).
void write_scalar(Normalizer& n, const JsonRef value) noexcept {
    if (is_string(n.tree, value)) {
        n.w.string(string_of(n.tree, value));
    } else if (is_boolean(n.tree, value)) {
        n.w.boolean(boolean_of(n.tree, value));
    } else {
        n.w.unsigned_integer(integer_of(n.tree, value));
    }
}

// Copies a member, written or not, with a default when absent.
void write_string_or(Normalizer& n, const JsonRef object, const TextView key, const TextView fallback) noexcept {
    const Optional<JsonRef> value = member(n, object, key);
    n.w.key(key);
    if (value.present()) {
        n.w.string(string_of(n.tree, *value.value()));
    } else {
        n.w.string(fallback);
    }
}

void write_boolean_or(Normalizer& n, const JsonRef object, const TextView key, const bool fallback) noexcept {
    const Optional<JsonRef> value = member(n, object, key);
    n.w.key(key);
    n.w.boolean(value.present() ? boolean_of(n.tree, *value.value()) : fallback);
}

void write_integer_or(Normalizer& n, const JsonRef object, const TextView key, const u64 fallback) noexcept {
    const Optional<JsonRef> value = member(n, object, key);
    n.w.key(key);
    n.w.unsigned_integer(value.present() ? integer_of(n.tree, *value.value()) : fallback);
}

// --- author-named objects ----------------------------------------------------

// An OrderedTextIndex of an object's keys, for a walk in bytewise order.
bool sorted_keys(Normalizer& n, const JsonRef object, stxlib::OrderedTextIndex& keys) noexcept {
    Optional<JsonRef> child = n.tree.first_child(object);
    while (child.present()) {
        const stxlib::HashInserted inserted = keys.insert(n.tree.key(*child.value()));
        if (inserted.outcome == stxlib::HashInsertion::refused) {
            n.memory_failed = true;
            return false;
        }
        child = n.tree.next_sibling(*child.value());
    }
    return true;
}

// The members of an author-named object in bytewise order, each value
// written by `write_value`.
using ValueWriter = void (*)(Normalizer& n, JsonRef value, TextView name);

void write_sorted_object(Normalizer& n, const JsonRef object, const ValueWriter write_value) noexcept {
    stxlib::OrderedTextIndex keys{};
    n.w.begin_object();
    if (sorted_keys(n, object, keys)) {
        stxlib::HashSlot slot = keys.first();
        while (slot.found) {
            const TextView name = keys.key_at(slot.slot);
            const Optional<JsonRef> value = member(n, object, name);
            n.w.key(name);
            write_value(n, *value.value(), name);
            slot = keys.after(name);
        }
    }
    n.w.end_object();
}

void write_scalar_value(Normalizer& n, const JsonRef value, const TextView name) noexcept {
    (void)name;
    write_scalar(n, value);
}

void write_assignments_value(Normalizer& n, const JsonRef value, const TextView name) noexcept {
    (void)name;
    write_sorted_object(n, value, write_scalar_value);
}

// --- conditions (N1, N3) -------------------------------------------------------

// A condition set in vocabulary order; a single value becomes a
// one-element array.
void write_set(Normalizer& n, const JsonRef value, const Vocabulary& vocabulary) noexcept {
    n.w.begin_array();
    for (u32 v = 0; v < vocabulary.count; ++v) {
        const TextView wanted = vocabulary.values[v];
        bool held = false;
        if (is_string(n.tree, value)) {
            held = string_of(n.tree, value) == wanted;
        } else {
            Optional<JsonRef> item = n.tree.first_child(value);
            while (item.present()) {
                if (string_of(n.tree, *item.value()) == wanted) held = true;
                item = n.tree.next_sibling(*item.value());
            }
        }
        if (held) n.w.string(wanted);
    }
    n.w.end_array();
}

// An enumerated feature's condition: its declared values, in their order,
// that the condition holds. A boolean feature's value stays a boolean.
void write_feature_condition(Normalizer& n, const JsonRef value, const TextView name) noexcept {
    if (is_boolean(n.tree, value)) {
        n.w.boolean(boolean_of(n.tree, value));
        return;
    }
    const Optional<JsonRef> feature = n.features.present() ? member(n, *n.features.value(), name) : Optional<JsonRef>();
    if (!feature.present()) {
        n.w.begin_array();
        n.w.end_array();
        return;
    }
    const JsonRef values = *member(n, *feature.value(), "values").value();
    n.w.begin_array();
    Optional<JsonRef> declared = n.tree.first_child(values);
    while (declared.present()) {
        const TextView wanted = string_of(n.tree, *declared.value());
        bool held = false;
        if (is_string(n.tree, value)) {
            held = string_of(n.tree, value) == wanted;
        } else {
            Optional<JsonRef> item = n.tree.first_child(value);
            while (item.present()) {
                if (string_of(n.tree, *item.value()) == wanted) held = true;
                item = n.tree.next_sibling(*item.value());
            }
        }
        if (held) n.w.string(wanted);
        declared = n.tree.next_sibling(*declared.value());
    }
    n.w.end_array();
}

void write_when(Normalizer& n, const JsonRef when) noexcept {
    n.w.begin_object();
    const Optional<JsonRef> arch = member(n, when, "arch");
    if (arch.present()) {
        n.w.key("arch");
        write_set(n, *arch.value(), arch_vocabulary);
    }
    const Optional<JsonRef> features = member(n, when, "features");
    if (features.present()) {
        n.w.key("features");
        write_sorted_object(n, *features.value(), write_feature_condition);
    }
    const Optional<JsonRef> instrument = member(n, when, "instrument");
    if (instrument.present()) {
        n.w.key("instrument");
        write_set(n, *instrument.value(), instrument_vocabulary);
    }
    const Optional<JsonRef> os = member(n, when, "os");
    if (os.present()) {
        n.w.key("os");
        write_set(n, *os.value(), os_vocabulary);
    }
    n.w.end_object();
}

void write_when_member(Normalizer& n, const JsonRef object) noexcept {
    if (!is_object(n.tree, object)) return;
    const Optional<JsonRef> when = member(n, object, "when");
    if (!when.present()) return;
    n.w.key("when");
    write_when(n, *when.value());
}

// --- entries (N1) ----------------------------------------------------------------

void write_file_entry(Normalizer& n, const JsonRef entry) noexcept {
    n.w.begin_object();
    if (is_string(n.tree, entry)) {
        write_string_member(n, "path", string_of(n.tree, entry));
        n.w.end_object();
        return;
    }
    const Optional<JsonRef> fragment = member(n, entry, "fragment");
    if (fragment.present()) write_string_member(n, "fragment", string_of(n.tree, *fragment.value()));
    const Optional<JsonRef> generated = member(n, entry, "generated");
    if (generated.present()) write_string_member(n, "generated", string_of(n.tree, *generated.value()));
    const Optional<JsonRef> output = member(n, entry, "output");
    if (output.present()) write_string_member(n, "output", string_of(n.tree, *output.value()));
    const Optional<JsonRef> path = member(n, entry, "path");
    if (path.present()) write_string_member(n, "path", string_of(n.tree, *path.value()));
    const Optional<JsonRef> system = member(n, entry, "system");
    if (system.present()) write_string_member(n, "system", string_of(n.tree, *system.value()));
    const Optional<JsonRef> tree = member(n, entry, "tree");
    if (tree.present()) write_string_member(n, "tree", string_of(n.tree, *tree.value()));
    write_when_member(n, entry);
    n.w.end_object();
}

void write_file_list(Normalizer& n, const JsonRef list) noexcept {
    n.w.begin_array();
    Optional<JsonRef> element = n.tree.first_child(list);
    while (element.present()) {
        write_file_entry(n, *element.value());
        element = n.tree.next_sibling(*element.value());
    }
    n.w.end_array();
}

// A list of `key` entries: a string becomes {key: string}; a table keeps
// its `when`. `key` sorts before or after "when" as `when_first` says.
void write_keyed_list(Normalizer& n, const JsonRef list, const TextView key, const bool when_first) noexcept {
    n.w.begin_array();
    Optional<JsonRef> element = n.tree.first_child(list);
    while (element.present()) {
        const JsonRef entry = *element.value();
        n.w.begin_object();
        const TextView text = is_string(n.tree, entry) ? string_of(n.tree, entry)
                                                       : string_of(n.tree, *member(n, entry, key).value());
        if (when_first) {
            write_when_member(n, entry);
            write_string_member(n, key, text);
        } else {
            write_string_member(n, key, text);
            write_when_member(n, entry);
        }
        n.w.end_object();
        element = n.tree.next_sibling(entry);
    }
    n.w.end_array();
}

// A list member with its default `[]` when absent.
void write_file_list_member(Normalizer& n, const JsonRef target, const TextView key) noexcept {
    const Optional<JsonRef> list = member(n, target, key);
    n.w.key(key);
    if (!list.present()) {
        n.w.begin_array();
        n.w.end_array();
        return;
    }
    write_file_list(n, *list.value());
}

void write_keyed_list_member(Normalizer& n, const JsonRef target, const TextView key, const TextView entry_key,
                             const bool when_first) noexcept {
    const Optional<JsonRef> list = member(n, target, key);
    n.w.key(key);
    if (!list.present()) {
        n.w.begin_array();
        n.w.end_array();
        return;
    }
    write_keyed_list(n, *list.value(), entry_key, when_first);
}

void write_strings(Normalizer& n, const JsonRef list) noexcept {
    n.w.begin_array();
    Optional<JsonRef> element = n.tree.first_child(list);
    while (element.present()) {
        n.w.string(string_of(n.tree, *element.value()));
        element = n.tree.next_sibling(*element.value());
    }
    n.w.end_array();
}

void write_strings_member(Normalizer& n, const JsonRef object, const TextView key) noexcept {
    const Optional<JsonRef> list = member(n, object, key);
    n.w.key(key);
    if (!list.present()) {
        n.w.begin_array();
        n.w.end_array();
        return;
    }
    write_strings(n, *list.value());
}

// A convention's tree, `{"tree":<text>}` in a one-element list.
void write_convention(Normalizer& n, const TextView key, const TextView first, const TextView second,
                      const TextView third) noexcept {
    stxlib::Utf8String path{};
    const bool built = path.append(first).succeeded() && path.append(second).succeeded() &&
                       path.append(third).succeeded();
    if (!built) n.memory_failed = true;
    n.w.key(key);
    n.w.begin_array();
    n.w.begin_object();
    write_string_member(n, "tree", path.view());
    n.w.end_object();
    n.w.end_array();
}

// --- targets (N2) ------------------------------------------------------------------

void write_sources_or_convention(Normalizer& n, const JsonRef target, const TextView first, const TextView second,
                                 const TextView third, const bool convention) noexcept {
    const Optional<JsonRef> sources = member(n, target, "sources");
    if (sources.present() || !convention) {
        write_file_list_member(n, target, "sources");
        return;
    }
    write_convention(n, "sources", first, second, third);
}

void write_shared_list_keys_a(Normalizer& n, const JsonRef target) noexcept {
    // defines
    write_keyed_list_member(n, target, "defines", "define", false);
}

void write_link_keys(Normalizer& n, const JsonRef target) noexcept {
    write_file_list_member(n, target, "link");
    write_keyed_list_member(n, target, "link_words", "word", true);
}

void write_library(Normalizer& n, const JsonRef target, const TextView name) noexcept {
    const bool own = name == n.package_name;
    n.w.begin_object();
    if (program(n)) {
        write_file_list_member(n, target, "headers");
        write_string_member(n, "kind", "library");
        write_link_keys(n, target);
        write_string_member(n, "name", name);
        write_file_list_member(n, target, "sources");
        write_keyed_list_member(n, target, "uses", "ref", false);
        n.w.end_object();
        return;
    }
    const Optional<JsonRef> type = member(n, target, "type");
    const bool shared = type.present() && string_of(n.tree, *type.value()) == TextView("shared");
    if (shared) write_integer_or(n, target, "abi_version", 1);
    write_boolean_or(n, target, "bundle", false);
    write_shared_list_keys_a(n, target);
    write_boolean_or(n, target, "export", false);
    if (shared) {
        n.w.key("exports");
        write_file_entry(n, *member(n, target, "exports").value());
    }
    if (member(n, target, "headers").present()) {
        write_file_list_member(n, target, "headers");
    } else if (own) {
        write_convention(n, "headers", "include/", n.package_name, "");
    } else {
        stxlib::Utf8String inner{};
        const bool built = inner.append(n.package_name).succeeded() && inner.append("/").succeeded();
        if (!built) n.memory_failed = true;
        write_convention(n, "headers", "include/", inner.view(), name);
    }
    write_file_list_member(n, target, "internal_headers");
    write_string_member(n, "kind", "library");
    write_link_keys(n, target);
    write_string_member(n, "name", name);
    write_keyed_list_member(n, target, "public_defines", "define", false);
    if (own) {
        write_sources_or_convention(n, target, "src", "", "", true);
    } else {
        write_sources_or_convention(n, target, "src/", name, "", true);
    }
    const Optional<JsonRef> system = member(n, target, "system_headers");
    if (system.present()) {
        n.w.key("system_headers");
        n.w.begin_object();
        write_string_member(n, "directory", string_of(n.tree, *member(n, *system.value(), "directory").value()));
        n.w.key("files");
        write_file_list(n, *member(n, *system.value(), "files").value());
        write_string_or(n, *system.value(), "place", "first");
        n.w.end_object();
    }
    write_string_or(n, target, "type", "static");
    write_keyed_list_member(n, target, "uses", "ref", false);
    write_when_member(n, target);
    write_boolean_or(n, target, "whole", false);
    n.w.end_object();
}

void write_executable(Normalizer& n, const JsonRef target, const TextView name) noexcept {
    n.w.begin_object();
    write_shared_list_keys_a(n, target);
    write_boolean_or(n, target, "install", true);
    write_string_member(n, "kind", "executable");
    write_link_keys(n, target);
    write_string_member(n, "name", name);
    if (name == n.package_name) {
        write_sources_or_convention(n, target, "src", "", "", true);
    } else {
        write_sources_or_convention(n, target, "src/", name, "", true);
    }
    write_keyed_list_member(n, target, "uses", "ref", false);
    write_when_member(n, target);
    n.w.end_object();
}

void write_tool(Normalizer& n, const JsonRef target, const TextView name) noexcept {
    n.w.begin_object();
    if (program(n)) {
        write_string_member(n, "kind", "tool");
        write_string_member(n, "name", name);
        write_file_list_member(n, target, "sources");
        write_keyed_list_member(n, target, "uses", "ref", false);
        n.w.end_object();
        return;
    }
    const Optional<JsonRef> external = member(n, target, "external");
    write_shared_list_keys_a(n, target);
    write_boolean_or(n, target, "export", false);
    if (external.present()) write_string_member(n, "external", string_of(n.tree, *external.value()));
    write_string_member(n, "kind", "tool");
    write_link_keys(n, target);
    write_string_member(n, "name", name);
    write_sources_or_convention(n, target, "tools/", name, "", !external.present());
    write_keyed_list_member(n, target, "uses", "ref", false);
    write_when_member(n, target);
    n.w.end_object();
}

void write_environment_value(Normalizer& n, const JsonRef value, const TextView name) noexcept {
    (void)name;
    n.w.string(string_of(n.tree, value));
}

void write_run(Normalizer& n, const Optional<JsonRef> run) noexcept {
    n.w.begin_object();
    if (!run.present()) {
        write_empty_array(n, "args");
        write_empty_object(n, "env");
        write_empty_array(n, "labels");
        write_string_member(n, "name", "");
        n.w.key("timeout");
        n.w.unsigned_integer(60);
        n.w.end_object();
        return;
    }
    const JsonRef table = *run.value();
    write_strings_member(n, table, "args");
    const Optional<JsonRef> env = member(n, table, "env");
    n.w.key("env");
    if (env.present()) {
        write_sorted_object(n, *env.value(), write_environment_value);
    } else {
        n.w.begin_object();
        n.w.end_object();
    }
    write_strings_member(n, table, "labels");
    write_string_or(n, table, "name", "");
    write_integer_or(n, table, "timeout", 60);
    write_when_member(n, table);
    n.w.end_object();
}

void write_runs(Normalizer& n, const JsonRef target) noexcept {
    const Optional<JsonRef> runs = member(n, target, "runs");
    n.w.key("runs");
    n.w.begin_array();
    if (!runs.present()) {
        write_run(n, Optional<JsonRef>());
    } else {
        Optional<JsonRef> element = n.tree.first_child(*runs.value());
        while (element.present()) {
            write_run(n, element);
            element = n.tree.next_sibling(*element.value());
        }
    }
    n.w.end_array();
}

void write_test(Normalizer& n, const JsonRef target, const TextView name) noexcept {
    n.w.begin_object();
    write_file_list_member(n, target, "data");
    if (program(n)) {
        write_string_member(n, "kind", "test");
        write_string_member(n, "name", name);
        write_file_list_member(n, target, "sources");
        write_keyed_list_member(n, target, "uses", "ref", false);
        n.w.end_object();
        return;
    }
    const Optional<JsonRef> program_ref = member(n, target, "program");
    write_shared_list_keys_a(n, target);
    write_string_member(n, "kind", "test");
    write_link_keys(n, target);
    write_string_member(n, "name", name);
    if (program_ref.present()) write_string_member(n, "program", string_of(n.tree, *program_ref.value()));
    const Optional<JsonRef> runner = member(n, target, "runner");
    if (runner.present()) write_string_member(n, "runner", string_of(n.tree, *runner.value()));
    write_runs(n, target);
    write_sources_or_convention(n, target, "tests/", name, "", !program_ref.present());
    write_keyed_list_member(n, target, "uses", "ref", false);
    write_when_member(n, target);
    n.w.end_object();
}

void write_test_set(Normalizer& n, const JsonRef target, const TextView name) noexcept {
    n.w.begin_object();
    write_file_list_member(n, target, "data");
    write_shared_list_keys_a(n, target);
    write_string_member(n, "kind", "test_set");
    write_link_keys(n, target);
    write_string_member(n, "name", name);
    const Optional<JsonRef> runner = member(n, target, "runner");
    if (runner.present()) write_string_member(n, "runner", string_of(n.tree, *runner.value()));
    write_runs(n, target);
    write_file_list_member(n, target, "sources");
    const Optional<JsonRef> tree = member(n, target, "tree");
    if (tree.present()) {
        write_string_member(n, "tree", string_of(n.tree, *tree.value()));
    } else {
        stxlib::Utf8String path{};
        const bool built = path.append("tests/").succeeded() && path.append(name).succeeded();
        if (!built) n.memory_failed = true;
        write_string_member(n, "tree", path.view());
    }
    write_keyed_list_member(n, target, "uses", "ref", false);
    write_when_member(n, target);
    n.w.end_object();
}

void write_output(Normalizer& n, const JsonRef output) noexcept {
    n.w.begin_object();
    const TextView name = is_string(n.tree, output) ? string_of(n.tree, output)
                                                    : string_of(n.tree, *member(n, output, "name").value());
    write_string_member(n, "name", name);
    if (!is_string(n.tree, output) && member(n, output, "role").present()) {
        write_string_member(n, "role", string_of(n.tree, *member(n, output, "role").value()));
    } else {
        write_string_member(n, "role", role_by_extension(name));
    }
    n.w.end_object();
}

void write_generate(Normalizer& n, const JsonRef target, const TextView name) noexcept {
    n.w.begin_object();
    write_strings_member(n, target, "args");
    write_file_list_member(n, target, "inputs");
    write_string_member(n, "kind", "generate");
    write_string_member(n, "name", name);
    n.w.key("outputs");
    n.w.begin_array();
    Optional<JsonRef> element = n.tree.first_child(*member(n, target, "outputs").value());
    while (element.present()) {
        write_output(n, *element.value());
        element = n.tree.next_sibling(*element.value());
    }
    n.w.end_array();
    write_string_member(n, "tool", string_of(n.tree, *member(n, target, "tool").value()));
    n.w.end_object();
}

void write_target(Normalizer& n, const JsonRef target) noexcept {
    const TextView kind = string_of(n.tree, *member(n, target, "kind").value());
    const TextView name = string_of(n.tree, *member(n, target, "name").value());
    if (kind == TextView("library")) {
        write_library(n, target, name);
    } else if (kind == TextView("executable")) {
        write_executable(n, target, name);
    } else if (kind == TextView("tool")) {
        write_tool(n, target, name);
    } else if (kind == TextView("test")) {
        write_test(n, target, name);
    } else if (kind == TextView("test_set")) {
        write_test_set(n, target, name);
    } else {
        write_generate(n, target, name);
    }
}

// --- root sections -------------------------------------------------------------------

void write_dependency(Normalizer& n, const JsonRef dependency, const TextView name) noexcept {
    n.w.begin_object();
    const Optional<JsonRef> branch = member(n, dependency, "branch");
    if (branch.present()) write_string_member(n, "branch", string_of(n.tree, *branch.value()));
    const Optional<JsonRef> features = member(n, dependency, "features");
    n.w.key("features");
    if (features.present()) {
        write_sorted_object(n, *features.value(), write_scalar_value);
    } else {
        n.w.begin_object();
        n.w.end_object();
    }
    write_string_member(n, "git", string_of(n.tree, *member(n, dependency, "git").value()));
    write_string_or(n, dependency, "package", name);
    const Optional<JsonRef> rev = member(n, dependency, "rev");
    if (rev.present()) write_string_member(n, "rev", string_of(n.tree, *rev.value()));
    const Optional<JsonRef> tag = member(n, dependency, "tag");
    if (tag.present()) write_string_member(n, "tag", string_of(n.tree, *tag.value()));
    write_when_member(n, dependency);
    n.w.end_object();
}

void write_feature(Normalizer& n, const JsonRef feature, const TextView name) noexcept {
    (void)name;
    n.w.begin_object();
    if (is_boolean(n.tree, feature)) {
        n.w.key("default");
        n.w.boolean(boolean_of(n.tree, feature));
        n.w.end_object();
        return;
    }
    write_string_member(n, "default", string_of(n.tree, *member(n, feature, "default").value()));
    n.w.key("values");
    write_strings(n, *member(n, feature, "values").value());
    n.w.end_object();
}

void write_profile(Normalizer& n, const JsonRef profile) noexcept {
    n.w.begin_object();
    write_string_or(n, profile, "debug", "none");
    const Optional<JsonRef> dependencies = member(n, profile, "dependencies");
    n.w.key("dependencies");
    if (dependencies.present()) {
        write_sorted_object(n, *dependencies.value(), write_assignments_value);
    } else {
        n.w.begin_object();
        n.w.end_object();
    }
    const Optional<JsonRef> features = member(n, profile, "features");
    n.w.key("features");
    if (features.present()) {
        write_sorted_object(n, *features.value(), write_scalar_value);
    } else {
        n.w.begin_object();
        n.w.end_object();
    }
    write_string_or(n, profile, "instrument", "none");
    write_string_member(n, "name", string_of(n.tree, *member(n, profile, "name").value()));
    write_string_or(n, profile, "opt", "o2");
    n.w.end_object();
}

void write_install(Normalizer& n, const JsonRef install) noexcept {
    n.w.begin_object();
    n.w.key("files");
    write_file_list(n, *member(n, install, "files").value());
    write_string_member(n, "to", string_of(n.tree, *member(n, install, "to").value()));
    write_when_member(n, install);
    n.w.end_object();
}

using ElementWriter = void (*)(Normalizer& n, JsonRef element);

void write_array_section(Normalizer& n, const JsonRef root, const TextView key, const ElementWriter write) noexcept {
    const Optional<JsonRef> section = member(n, root, key);
    n.w.key(key);
    n.w.begin_array();
    if (section.present()) {
        Optional<JsonRef> element = n.tree.first_child(*section.value());
        while (element.present()) {
            write(n, *element.value());
            element = n.tree.next_sibling(*element.value());
        }
    }
    n.w.end_array();
}

void write_object_section(Normalizer& n, const JsonRef root, const TextView key, const ValueWriter write) noexcept {
    const Optional<JsonRef> section = member(n, root, key);
    n.w.key(key);
    if (section.present()) {
        write_sorted_object(n, *section.value(), write);
    } else {
        n.w.begin_object();
        n.w.end_object();
    }
}

void write_root(Normalizer& n) noexcept {
    const JsonRef root = n.tree.root();
    n.w.begin_object();
    if (n.kind == ManifestKind::workspace) {
        n.w.key("format");
        n.w.unsigned_integer(1);
        write_array_section(n, root, "profile", write_profile);
        const JsonRef workspace = *member(n, root, "workspace").value();
        n.w.key("workspace");
        n.w.begin_object();
        n.w.key("members");
        write_strings(n, *member(n, workspace, "members").value());
        n.w.end_object();
        n.w.end_object();
        return;
    }
    const JsonRef package = *member(n, root, "package").value();
    if (program(n)) {
        n.w.key("format");
        n.w.unsigned_integer(1);
        n.w.key("package");
        n.w.begin_object();
        write_string_member(n, "kind", "mir-program");
        write_string_member(n, "name", n.package_name);
        n.w.end_object();
        write_array_section(n, root, "target", write_target);
        n.w.end_object();
        return;
    }
    write_object_section(n, root, "dependencies", write_dependency);
    write_object_section(n, root, "features", write_feature);
    n.w.key("format");
    n.w.unsigned_integer(1);
    write_array_section(n, root, "install", write_install);
    n.w.key("package");
    n.w.begin_object();
    write_boolean_or(n, package, "exceptions", true);
    write_string_member(n, "kind", "package");
    write_string_member(n, "name", n.package_name);
    write_string_or(n, package, "rules", "ordinary");
    n.w.end_object();
    write_array_section(n, root, "profile", write_profile);
    write_array_section(n, root, "target", write_target);
    n.w.end_object();
}

// The writer's outcome: a byte limit met is canonical-too-large at 1:1 in
// the syntax form; any other failure belongs to no input.
bool finish_writer(FailureBuilder& failures, const stxlib::JsonWriter& w, const bool memory_failed) noexcept {
    if (memory_failed) return failures.fault(stxlib::ErrorKind::out_of_memory);
    const stxlib::OperationStatus status = w.status();
    const stxlib::ErrorRecord* error = status.error();
    if (error == nullptr) {
        if (!w.complete()) return failures.fault(stxlib::ErrorKind::internal_failure);
        return true;
    }
    if ((*error).kind() == stxlib::ErrorKind::limit_exceeded) {
        return failures.fail_at(ManifestClass::canonical_too_large, root_position);
    }
    if ((*error).kind() == stxlib::ErrorKind::out_of_memory) return failures.fault(stxlib::ErrorKind::out_of_memory);
    return failures.fault(stxlib::ErrorKind::internal_failure);
}

// --- the plain-tree writer -----------------------------------------------------------

struct PlainFrame final {
    JsonRef container{};
    bool object{false};
    stxlib::OrderedTextIndex keys{}; // an object's names, for bytewise order
    TextView last{};                 // the object's last name written
    bool started{false};
    Optional<JsonRef> next{};        // an array's next element
};

constexpr usize plain_depth = 10;

void begin_container(const JsonDocument& tree, stxlib::JsonWriter& w, const JsonRef value, PlainFrame& frame,
                     bool& memory_failed) noexcept {
    frame.container = value;
    frame.object = tree.is(value, JsonKind::object);
    frame.started = false;
    frame.last = TextView();
    frame.keys.clear();
    if (frame.object) {
        w.begin_object();
        Optional<JsonRef> child = tree.first_child(value);
        while (child.present()) {
            if (frame.keys.insert(tree.key(*child.value())).outcome == stxlib::HashInsertion::refused) {
                memory_failed = true;
            }
            child = tree.next_sibling(*child.value());
        }
    } else {
        w.begin_array();
        frame.next = tree.first_child(value);
    }
}

} // namespace

bool normalize_manifest(FailureBuilder& failures, const ManifestKind kind, stxlib::Utf8String& canonical) noexcept {
    const JsonDocument& tree = failures.tree();
    CanonicalWriter output(canonical, canonical_output_limit);
    TextView package_name{};
    const Optional<JsonRef> package = member_of(tree, tree.root(), "package");
    if (package.present()) {
        const Optional<JsonRef> name = member_of(tree, *package.value(), "name");
        if (name.present()) package_name = string_of(tree, *name.value());
    }
    Normalizer n{tree, output.writer(), kind, package_name, member_of(tree, tree.root(), "features"), false};
    write_root(n);
    return finish_writer(failures, output.writer(), n.memory_failed);
}

stxlib::OperationStatus write_plain_tree_t::operator()(const JsonDocument& tree,
                                                       stxlib::Utf8String& output) const noexcept {
    stxlib::OperationStatus cleared = output.assign("");
    if (cleared.failed()) return cleared;
    CanonicalWriter canonical(output, canonical_output_limit);
    stxlib::JsonWriter& w = canonical.writer();
    bool memory_failed = false;
    stxlib::InlineVector<PlainFrame, plain_depth> stack{};
    PlainFrame first{};
    begin_container(tree, w, tree.root(), first, memory_failed);
    if (!stack.push(static_cast<PlainFrame&&>(first))) {
        return stxlib::OperationStatus::failure(manifest_fault(stxlib::ErrorKind::internal_failure));
    }
    while (!stack.empty()) {
        PlainFrame& frame = *stack.last();
        Optional<JsonRef> child{};
        if (frame.object) {
            const stxlib::HashSlot slot = frame.started ? frame.keys.after(frame.last) : frame.keys.first();
            frame.started = true;
            if (slot.found) {
                frame.last = frame.keys.key_at(slot.slot);
                w.key(frame.last);
                child = tree.member(frame.container, frame.last);
            }
        } else if (frame.next.present()) {
            child = frame.next;
            frame.next = tree.next_sibling(*child.value());
        }
        if (!child.present()) {
            if (frame.object) {
                w.end_object();
            } else {
                w.end_array();
            }
            stack.remove_last();
            continue;
        }
        const JsonRef value = *child.value();
        const JsonKind kind = tree.kind(value);
        if (kind == JsonKind::object || kind == JsonKind::array) {
            PlainFrame inner{};
            begin_container(tree, w, value, inner, memory_failed);
            if (!stack.push(static_cast<PlainFrame&&>(inner))) {
                return stxlib::OperationStatus::failure(manifest_fault(stxlib::ErrorKind::internal_failure));
            }
        } else if (kind == JsonKind::string) {
            w.string(string_of(tree, value));
        } else if (kind == JsonKind::boolean) {
            w.boolean(boolean_of(tree, value));
        } else if (kind == JsonKind::number) {
            w.unsigned_integer(integer_of(tree, value));
        } else {
            w.null_value();
        }
    }
    if (memory_failed) return stxlib::OperationStatus::failure(manifest_fault(stxlib::ErrorKind::out_of_memory));
    return w.status();
}

ManifestRead read_manifest_tree_t::operator()(JsonDocument&& plain_tree, const View<char> bytes) const noexcept {
    ManifestKind kind = ManifestKind::package;
    stxlib::Utf8String canonical{};
    {
        FailureBuilder failures(bytes, plain_tree);
        const bool checked = check_manifest_schema(failures, kind) && normalize_manifest(failures, kind, canonical);
        if (!checked) {
            if (failures.faulted()) return ManifestRead::from_fault(*failures.fault());
            return ManifestRead::from_failure(failures.failure());
        }
    }
    ManifestDocument document{};
    ManifestDocumentAccess::set_kind(document, kind);
    if (!read_canonical_back(canonical.view(), ManifestDocumentAccess::canonical_tree(document))) {
        return ManifestRead::from_fault(manifest_fault(stxlib::ErrorKind::internal_failure));
    }
    ManifestDocumentAccess::canonical(document) = static_cast<stxlib::Utf8String&&>(canonical);
    ManifestDocumentAccess::plain_tree(document) = static_cast<JsonDocument&&>(plain_tree);
    return ManifestRead::from_document(static_cast<ManifestDocument&&>(document));
}

ManifestRead read_manifest_t::operator()(const View<char> bytes) const noexcept {
    if (bytes.count() > manifest_input_limit) {
        ManifestFailure failure{};
        failure.error_class = ManifestClass::too_large;
        failure.position = JsonPosition{0, 0, 0};
        return ManifestRead::from_failure(failure);
    }
    TomlRead read{};
    read_toml(bytes, read);
    if (read.outcome == TomlOutcome::failure) return ManifestRead::from_failure(read.failure);
    if (read.outcome == TomlOutcome::fault) return ManifestRead::from_fault(*read.fault.value());
    return read_manifest_tree(static_cast<JsonDocument&&>(read.tree), bytes);
}

} // namespace mir::boot
