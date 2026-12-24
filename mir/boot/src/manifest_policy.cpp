// The policy table, mir/boot/policy.toml (MANIFEST.md 4a): read by the one
// reader's syntax layer (R17), checked against section 4a's schema with the
// reader's classes and order (C1 to C5 per table, keys in document order),
// written in its canonical form, and read into rows of slot masks for the
// seed builder and MIR.Driver.

#include "manifest_internal.hpp"

namespace mir::boot {

namespace {

constexpr TextView exceptions_values[] = {"true", "false"};

// The slots of a row's `when`, in bytewise order of their names (the
// canonical order), each with its vocabulary and its PolicySlot.
struct SlotSpec final {
    TextView name;
    PolicySlot slot;
    Vocabulary vocabulary;
};

constexpr SlotSpec slot_specs[] = {
    {"arch", PolicySlot::arch, arch_vocabulary},
    {"debug", PolicySlot::debug, debug_vocabulary},
    {"exceptions", PolicySlot::exceptions, Vocabulary{exceptions_values, 2}},
    {"instrument", PolicySlot::instrument, instrument_vocabulary},
    {"kind", PolicySlot::kind, kind_vocabulary},
    {"language", PolicySlot::language, language_vocabulary},
    {"opt", PolicySlot::opt, opt_vocabulary},
    {"os", PolicySlot::os, os_vocabulary},
    {"rules", PolicySlot::rules, rules_vocabulary},
};
constexpr usize slot_spec_count = 9;

const SlotSpec* slot_spec(const TextView name) noexcept {
    for (usize i = 0; i < slot_spec_count; ++i) {
        if (slot_specs[i].name == name) return &slot_specs[i];
    }
    return nullptr;
}

constexpr MemberName row_names[] = {
    {"phase", true},
    {"when", true},
    {"words", true},
};

// The index of one condition value in the slot's vocabulary; the
// exceptions slot takes booleans, true first.
u32 condition_index(const JsonDocument& tree, const SlotSpec& spec, const JsonRef value) noexcept {
    if (spec.slot == PolicySlot::exceptions) {
        if (!is_boolean(tree, value)) return member_unknown;
        return boolean_of(tree, value) ? 0u : 1u;
    }
    if (!is_string(tree, value)) return member_unknown;
    return vocabulary_index(spec.vocabulary, string_of(tree, value));
}

bool scalar_of_slot(const JsonDocument& tree, const SlotSpec& spec, const JsonRef value) noexcept {
    if (spec.slot == PolicySlot::exceptions) return is_boolean(tree, value);
    return is_string(tree, value);
}

bool check_slot_value(FailureBuilder& f, const SlotSpec& spec, const JsonRef value) noexcept {
    const JsonDocument& tree = f.tree();
    if (scalar_of_slot(tree, spec, value)) {
        if (condition_index(tree, spec, value) == member_unknown) return f.fail_value(ManifestClass::bad_condition, value);
        return true;
    }
    if (!is_array(tree, value)) return f.fail_value(ManifestClass::wrong_type, value);
    if (tree.child_count(value) == 0) return f.fail_value(ManifestClass::bad_condition, value);
    u32 seen = 0;
    Optional<JsonRef> element = tree.first_child(value);
    u32 index = 0;
    while (element.present()) {
        const JsonRef item = *element.value();
        f.push_index(index);
        if (!scalar_of_slot(tree, spec, item)) return f.fail_value(ManifestClass::wrong_type, item);
        const u32 at = condition_index(tree, spec, item);
        if (at == member_unknown) return f.fail_value(ManifestClass::bad_condition, item);
        if ((seen & (1u << at)) != 0) return f.fail_value(ManifestClass::duplicate_value, item);
        seen = seen | (1u << at);
        f.pop();
        element = tree.next_sibling(item);
        index = index + 1;
    }
    return true;
}

bool check_row_when(FailureBuilder& f, const JsonRef when) noexcept {
    const JsonDocument& tree = f.tree();
    if (!is_object(tree, when)) return f.fail_value(ManifestClass::wrong_type, when);
    Optional<JsonRef> member = tree.first_child(when);
    while (member.present()) {
        const JsonRef value = *member.value();
        const TextView name = tree.key(value);
        f.push_key(name);
        const SlotSpec* spec = slot_spec(name);
        if (spec == nullptr) return f.fail_name(ManifestClass::bad_condition, value);
        if (!check_slot_value(f, *spec, value)) return false;
        f.pop();
        member = tree.next_sibling(value);
    }
    return true;
}

bool check_row_words(FailureBuilder& f, const JsonRef words) noexcept {
    const JsonDocument& tree = f.tree();
    if (!is_array(tree, words)) return f.fail_value(ManifestClass::wrong_type, words);
    if (tree.child_count(words) == 0) return f.fail_value(ManifestClass::bad_value, words);
    Optional<JsonRef> element = tree.first_child(words);
    u32 index = 0;
    while (element.present()) {
        const JsonRef word = *element.value();
        f.push_index(index);
        if (!is_string(tree, word)) return f.fail_value(ManifestClass::wrong_type, word);
        if (!is_policy_word(string_of(tree, word))) return f.fail_value(ManifestClass::bad_value, word);
        f.pop();
        element = tree.next_sibling(word);
        index = index + 1;
    }
    return true;
}

bool check_row(FailureBuilder& f, const JsonRef row) noexcept {
    const JsonDocument& tree = f.tree();
    if (!is_object(tree, row)) return f.fail_value(ManifestClass::wrong_type, row);
    MemberMatches matches{};
    if (!check_members(tree, row, View<MemberName>(row_names), matches)) {
        return f.fault(stxlib::ErrorKind::internal_failure);
    }
    Optional<JsonRef> member = tree.first_child(row);
    u32 index = 0;
    while (member.present()) {
        const JsonRef value = *member.value();
        f.push_key(tree.key(value));
        const u32 name = index < matches.members ? matches.member_names[index] : member_unknown;
        if (name == member_unknown) return f.fail_name(ManifestClass::unknown_key, value);
        bool passed = true;
        if (name == 0) {
            if (!is_string(tree, value)) return f.fail_value(ManifestClass::wrong_type, value);
            if (vocabulary_index(phase_vocabulary, string_of(tree, value)) == member_unknown) {
                return f.fail_value(ManifestClass::bad_value, value);
            }
        } else if (name == 1) {
            passed = check_row_when(f, value);
        } else {
            passed = check_row_words(f, value);
        }
        if (!passed) return false;
        f.pop();
        member = tree.next_sibling(value);
        index = index + 1;
    }
    if (matches.absent > 0) return f.fail_missing(row, row_names[matches.absent_required[0]].name, false);
    return true;
}

// --- the canonical form ------------------------------------------------------------

void write_slot(const JsonDocument& tree, stxlib::JsonWriter& w, const SlotSpec& spec, const JsonRef value) noexcept {
    w.begin_array();
    for (u32 v = 0; v < spec.vocabulary.count; ++v) {
        bool held = false;
        if (scalar_of_slot(tree, spec, value)) {
            held = condition_index(tree, spec, value) == v;
        } else {
            Optional<JsonRef> item = tree.first_child(value);
            while (item.present()) {
                if (condition_index(tree, spec, *item.value()) == v) held = true;
                item = tree.next_sibling(*item.value());
            }
        }
        if (!held) continue;
        if (spec.slot == PolicySlot::exceptions) {
            w.boolean(v == 0);
        } else {
            w.string(spec.vocabulary.values[v]);
        }
    }
    w.end_array();
}

} // namespace

bool check_policy_schema(FailureBuilder& f) noexcept {
    const JsonDocument& tree = f.tree();
    Optional<JsonRef> member = tree.first_child(tree.root());
    while (member.present()) {
        const JsonRef section = *member.value();
        const TextView name = tree.key(section);
        member = tree.next_sibling(section);
        if (name == TextView("format")) continue;
        f.push_key(name);
        if (name != TextView("row")) return f.fail_name(ManifestClass::unknown_section, section);
        if (!is_array(tree, section)) return f.fail_value(ManifestClass::wrong_type, section);
        Optional<JsonRef> element = tree.first_child(section);
        u32 index = 0;
        while (element.present()) {
            f.push_index(index);
            if (!check_row(f, *element.value())) return false;
            f.pop();
            element = tree.next_sibling(*element.value());
            index = index + 1;
        }
        f.pop();
    }
    return true;
}

bool normalize_policy(FailureBuilder& f, stxlib::Utf8String& canonical) noexcept {
    const JsonDocument& tree = f.tree();
    CanonicalWriter output(canonical, canonical_output_limit);
    stxlib::JsonWriter& w = output.writer();
    w.begin_object();
    w.key("format");
    w.unsigned_integer(1);
    w.key("row");
    w.begin_array();
    const Optional<JsonRef> rows = member_of(tree, tree.root(), "row");
    if (rows.present()) {
        Optional<JsonRef> element = tree.first_child(*rows.value());
        while (element.present()) {
            const JsonRef row = *element.value();
            w.begin_object();
            w.key("phase");
            w.string(string_of(tree, *member_of(tree, row, "phase").value()));
            w.key("when");
            w.begin_object();
            const JsonRef when = *member_of(tree, row, "when").value();
            for (usize s = 0; s < slot_spec_count; ++s) {
                const Optional<JsonRef> value = member_of(tree, when, slot_specs[s].name);
                if (!value.present()) continue;
                w.key(slot_specs[s].name);
                write_slot(tree, w, slot_specs[s], *value.value());
            }
            w.end_object();
            w.key("words");
            w.begin_array();
            Optional<JsonRef> word = tree.first_child(*member_of(tree, row, "words").value());
            while (word.present()) {
                w.string(string_of(tree, *word.value()));
                word = tree.next_sibling(*word.value());
            }
            w.end_array();
            w.end_object();
            element = tree.next_sibling(row);
        }
    }
    w.end_array();
    w.end_object();
    const stxlib::OperationStatus status = w.status();
    const stxlib::ErrorRecord* error = status.error();
    if (error == nullptr) return true;
    if ((*error).kind() == stxlib::ErrorKind::limit_exceeded) {
        return f.fail_at(ManifestClass::canonical_too_large, root_position);
    }
    return f.fault((*error).kind() == stxlib::ErrorKind::out_of_memory ? stxlib::ErrorKind::out_of_memory
                                                                       : stxlib::ErrorKind::internal_failure);
}

namespace {

constexpr TextView phase_names[] = {"language", "target", "optimization", "instrument"};

// Reads the rows of the canonical document into masks and words.
bool read_rows(PolicyTable& table) noexcept {
    const JsonDocument& tree = PolicyTableAccess::canonical_tree(table);
    stxlib::Vector<PolicyRow>& rows = PolicyTableAccess::rows(table);
    stxlib::Vector<TextView>& words = PolicyTableAccess::words(table);
    const Optional<JsonRef> list = member_of(tree, tree.root(), "row");
    if (!list.present()) return false;
    Optional<JsonRef> element = tree.first_child(*list.value());
    while (element.present()) {
        const JsonRef node = *element.value();
        PolicyRow row{};
        const TextView phase = string_of(tree, *member_of(tree, node, "phase").value());
        for (u8 p = 0; p < 4; ++p) {
            if (phase_names[p] == phase) row.phase = static_cast<PolicyPhase>(p);
        }
        const JsonRef when = *member_of(tree, node, "when").value();
        for (usize s = 0; s < slot_spec_count; ++s) {
            const SlotSpec& spec = slot_specs[s];
            const usize slot = static_cast<usize>(spec.slot);
            const Optional<JsonRef> value = member_of(tree, when, spec.name);
            if (!value.present()) {
                row.admits[slot] = static_cast<u8>((1u << spec.vocabulary.count) - 1u);
                continue;
            }
            u8 mask = 0;
            Optional<JsonRef> item = tree.first_child(*value.value());
            while (item.present()) {
                const u32 at = condition_index(tree, spec, *item.value());
                if (at != member_unknown) mask = static_cast<u8>(mask | (1u << at));
                item = tree.next_sibling(*item.value());
            }
            row.admits[slot] = mask;
        }
        row.first_word = static_cast<u32>(words.count());
        Optional<JsonRef> word = tree.first_child(*member_of(tree, node, "words").value());
        while (word.present()) {
            TextView text = string_of(tree, *word.value());
            if (words.push(static_cast<TextView&&>(text)).failed()) return false;
            row.word_count = row.word_count + 1;
            word = tree.next_sibling(*word.value());
        }
        if (rows.push(static_cast<PolicyRow&&>(row)).failed()) return false;
        element = tree.next_sibling(node);
    }
    return true;
}

} // namespace

PolicyRead read_policy_table_t::operator()(const View<char> bytes) const noexcept {
    if (bytes.count() > manifest_input_limit) {
        ManifestFailure failure{};
        failure.error_class = ManifestClass::too_large;
        failure.position = JsonPosition{0, 0, 0};
        return PolicyRead::from_failure(failure);
    }
    TomlRead read{};
    read_toml(bytes, read);
    if (read.outcome == TomlOutcome::failure) return PolicyRead::from_failure(read.failure);
    if (read.outcome == TomlOutcome::fault) return PolicyRead::from_fault(*read.fault.value());
    PolicyTable table{};
    {
        FailureBuilder failures(bytes, read.tree);
        const bool checked =
            check_policy_schema(failures) && normalize_policy(failures, PolicyTableAccess::canonical(table));
        if (!checked) {
            if (failures.faulted()) return PolicyRead::from_fault(*failures.fault());
            return PolicyRead::from_failure(failures.failure());
        }
    }
    if (!read_canonical_back(table.canonical(), PolicyTableAccess::canonical_tree(table)) || !read_rows(table)) {
        return PolicyRead::from_fault(manifest_fault(stxlib::ErrorKind::out_of_memory));
    }
    return PolicyRead::from_document(static_cast<PolicyTable&&>(table));
}

} // namespace mir::boot
