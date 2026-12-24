// The mir-program model (MANIFEST.md 3.12, "From JSON to the model"): a
// canonical mir-program document read into blocks and records, the records
// of a block in the fixed order of 3.12 (headers; sources with each
// whole-step entry's generate record at its position; link; link-word;
// parent or uses; data). Every text borrows from the model's own copy of
// the canonical document.

#include "manifest_internal.hpp"

#include "stxlib/hash_map.hpp"

namespace mir::boot {

namespace {

constexpr u32 record_limit = 4096; // mir/boot/MANIFEST.md 2.7

stxlib::ErrorRecord model_error(const stxlib::ErrorKind kind) noexcept {
    const stxlib::ErrorRecord record = stxlib::ErrorRecord::make(kind, "mir.manifest.model");
    return record;
}

struct ModelBuilder final {
    const JsonDocument& tree;
    ProgramModel& model;
    stxlib::HashTextIndex step_names{}; // slot = step index
    stxlib::ErrorKind failure{stxlib::ErrorKind::invalid_argument};
    bool failed{false};
};

bool fail(ModelBuilder& b, const stxlib::ErrorKind kind) noexcept {
    if (!b.failed) b.failure = kind;
    b.failed = true;
    return false;
}

TextView text_member(const ModelBuilder& b, const JsonRef object, const TextView name) noexcept {
    const Optional<JsonRef> value = member_of(b.tree, object, name);
    if (!value.present()) return TextView();
    return string_of(b.tree, *value.value());
}

bool push_word(ModelBuilder& b, const TextView word) noexcept {
    TextView copy = word;
    if (ProgramModelAccess::step_words(b.model).push(static_cast<TextView&&>(copy)).failed()) {
        return fail(b, stxlib::ErrorKind::out_of_memory);
    }
    return true;
}

// Every generate step, in array order, with its literals, inputs and outputs.
bool read_steps(ModelBuilder& b, const JsonRef targets) noexcept {
    Optional<JsonRef> element = b.tree.first_child(targets);
    while (element.present()) {
        const JsonRef target = *element.value();
        element = b.tree.next_sibling(target);
        if (text_member(b, target, "kind") != TextView("generate")) continue;
        stxlib::Vector<TextView>& words = ProgramModelAccess::step_words(b.model);
        ModelStep step{};
        step.tool = text_member(b, target, "tool");
        const TextView keys[] = {"args", "inputs", "outputs"};
        for (usize k = 0; k < 3; ++k) {
            const u32 first = static_cast<u32>(words.count());
            const Optional<JsonRef> list = member_of(b.tree, target, keys[k]);
            if (!list.present()) return fail(b, stxlib::ErrorKind::invalid_argument);
            Optional<JsonRef> item = b.tree.first_child(*list.value());
            while (item.present()) {
                const JsonRef value = *item.value();
                TextView word{};
                if (k == 0) word = string_of(b.tree, value);
                if (k == 1) word = text_member(b, value, "path");
                if (k == 2) word = text_member(b, value, "name");
                if (!push_word(b, word)) return false;
                item = b.tree.next_sibling(value);
            }
            const u32 count = static_cast<u32>(words.count()) - first;
            if (k == 0) {
                step.first_literal = first;
                step.literal_count = count;
            } else if (k == 1) {
                step.first_input = first;
                step.input_count = count;
            } else {
                step.first_output = first;
                step.output_count = count;
            }
        }
        if (b.step_names.insert(text_member(b, target, "name")).outcome == stxlib::HashInsertion::refused) {
            return fail(b, stxlib::ErrorKind::out_of_memory);
        }
        if (ProgramModelAccess::steps(b.model).push(static_cast<ModelStep&&>(step)).failed()) {
            return fail(b, stxlib::ErrorKind::out_of_memory);
        }
    }
    return true;
}

ModelOs os_of(const TextView text) noexcept {
    if (text == TextView("linux")) return ModelOs::os_linux;
    if (text == TextView("macos")) return ModelOs::os_macos;
    if (text == TextView("windows")) return ModelOs::os_windows;
    return ModelOs::any;
}

ModelArch arch_of(const TextView text) noexcept {
    if (text == TextView("x86_64")) return ModelArch::arch_x86_64;
    if (text == TextView("aarch64")) return ModelArch::arch_aarch64;
    return ModelArch::any;
}

// The single value of a canonical condition set, or empty.
TextView single_condition(const ModelBuilder& b, const JsonRef when, const TextView slot) noexcept {
    const Optional<JsonRef> set = member_of(b.tree, when, slot);
    if (!set.present()) return TextView();
    const Optional<JsonRef> only = b.tree.first_child(*set.value());
    if (!only.present()) return TextView();
    return string_of(b.tree, *only.value());
}

bool push_record(ModelBuilder& b, ModelBlock& block, ModelRecord& record) noexcept {
    if (block.record_count >= record_limit) return fail(b, stxlib::ErrorKind::limit_exceeded);
    if (ProgramModelAccess::records(b.model).push(static_cast<ModelRecord&&>(record)).failed()) {
        return fail(b, stxlib::ErrorKind::out_of_memory);
    }
    block.record_count = block.record_count + 1;
    return true;
}

// The records of one list: `text_key` names the entry's text member.
bool read_list(ModelBuilder& b, ModelBlock& block, const JsonRef target, const TextView key, const RecordKind kind,
               const TextView text_key) noexcept {
    const Optional<JsonRef> list = member_of(b.tree, target, key);
    if (!list.present()) return true;
    Optional<JsonRef> element = b.tree.first_child(*list.value());
    while (element.present()) {
        const JsonRef entry = *element.value();
        ModelRecord record{};
        const Optional<JsonRef> generated = member_of(b.tree, entry, "generated");
        if (generated.present()) {
            const stxlib::HashSlot step = b.step_names.find(string_of(b.tree, *generated.value()));
            if (!step.found) return fail(b, stxlib::ErrorKind::invalid_argument);
            record.kind = RecordKind::generate;
            record.step = step.slot;
        } else {
            record.kind = kind;
            record.text = text_member(b, entry, text_key);
            if (kind == RecordKind::parent || kind == RecordKind::uses) {
                const ReferenceParts parts = split_reference(record.text);
                record.qualifier = parts.qualifier;
                record.name = parts.name;
            }
            const Optional<JsonRef> when = member_of(b.tree, entry, "when");
            if (when.present()) {
                record.os = os_of(single_condition(b, *when.value(), "os"));
                record.arch = arch_of(single_condition(b, *when.value(), "arch"));
            }
        }
        if (!push_record(b, block, record)) return false;
        element = b.tree.next_sibling(entry);
    }
    return true;
}

bool read_blocks(ModelBuilder& b, const JsonRef targets) noexcept {
    Optional<JsonRef> element = b.tree.first_child(targets);
    while (element.present()) {
        const JsonRef target = *element.value();
        element = b.tree.next_sibling(target);
        const TextView kind = text_member(b, target, "kind");
        if (kind == TextView("generate")) continue;
        ModelBlock block{};
        block.name = text_member(b, target, "name");
        block.first_record = static_cast<u32>(ProgramModelAccess::records(b.model).count());
        RecordKind reference = RecordKind::uses;
        if (kind == TextView("library")) {
            block.kind = BlockKind::module;
            reference = RecordKind::parent;
        } else if (kind == TextView("test")) {
            block.kind = BlockKind::test;
        } else if (kind == TextView("tool")) {
            block.kind = BlockKind::tool;
        } else {
            return fail(b, stxlib::ErrorKind::invalid_argument);
        }
        const bool read = read_list(b, block, target, "headers", RecordKind::header, "path") &&
                          read_list(b, block, target, "sources", RecordKind::source, "path") &&
                          read_list(b, block, target, "link", RecordKind::link, "path") &&
                          read_list(b, block, target, "link_words", RecordKind::link_word, "word") &&
                          read_list(b, block, target, "uses", reference, "ref") &&
                          read_list(b, block, target, "data", RecordKind::data, "path");
        if (!read) return false;
        if (ProgramModelAccess::blocks(b.model).push(static_cast<ModelBlock&&>(block)).failed()) {
            return fail(b, stxlib::ErrorKind::out_of_memory);
        }
    }
    return true;
}

} // namespace

stxlib::OperationResult<ProgramModel> read_program_model_t::operator()(const TextView canonical) const noexcept {
    ProgramModel model{};
    JsonDocument& tree = ProgramModelAccess::canonical_tree(model);
    if (!read_canonical_back(canonical, tree)) {
        return stxlib::OperationResult<ProgramModel>::failure(model_error(stxlib::ErrorKind::invalid_argument));
    }
    const Optional<JsonRef> package = member_of(tree, tree.root(), "package");
    const Optional<JsonRef> targets = member_of(tree, tree.root(), "target");
    if (!package.present() || !targets.present()) {
        return stxlib::OperationResult<ProgramModel>::failure(model_error(stxlib::ErrorKind::invalid_argument));
    }
    ModelBuilder b{tree, model};
    if (text_member(b, *package.value(), "kind") != TextView("mir-program")) {
        return stxlib::OperationResult<ProgramModel>::failure(model_error(stxlib::ErrorKind::invalid_argument));
    }
    ProgramModelAccess::set_program(model, text_member(b, *package.value(), "name"));
    if (!read_steps(b, *targets.value()) || !read_blocks(b, *targets.value())) {
        return stxlib::OperationResult<ProgramModel>::failure(model_error(b.failure));
    }
    return stxlib::OperationResult<ProgramModel>::success(static_cast<ProgramModel&&>(model));
}

} // namespace mir::boot
