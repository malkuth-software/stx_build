// Conversion from the line syntax of mir.manifest to mir.toml (MANIFEST.md
// section 9), and the verification of step 11.
//
// The line syntax is the one seedbuild version 2 reads: LF-terminated lines;
// a line is blank, a comment beginning `#`, or words separated by single
// spaces; `program <p>` first; blocks opened by `module`, `test` or `tool`;
// records `header`, `source`, `link`, `link-word`, `parent`, `uses`, `data`
// and `generate <tool> <inputs...> -> <outputs...>`; `source`, `link` and
// `link-word` take `when os <os>` and `when arch <arch>`. The converter
// checks the syntax only as far as it must to parse; meaning is checked by
// the reader when step 11 reads the output.

#include "manifest_internal.hpp"

#include "stxlib/numeric_text.hpp"

namespace mir::boot {

namespace {

enum class LineKind : u8 {
    header,
    source,
    link,
    link_word,
    parent,
    uses,
    data,
    generate,
};

struct LineRecord final {
    LineKind kind{LineKind::header};
    TextView text{};  // path, word or reference; the tool for generate
    TextView os{};    // empty: no condition
    TextView arch{};
    u32 first_word{0}; // generate: inputs then outputs, in LineManifest::words
    u32 input_count{0};
    u32 output_count{0};
    u32 line{0};
};

struct LineBlock final {
    BlockKind kind{BlockKind::module};
    TextView name{};
    u32 first_record{0};
    u32 record_count{0};
    u32 first_comment{0};
    u32 comment_count{0};
};

struct LineManifest final {
    TextView program{};
    stxlib::Vector<TextView> lead_comments{};
    stxlib::Vector<TextView> comments{};
    stxlib::Vector<LineBlock> blocks{};
    stxlib::Vector<LineRecord> records{};
    stxlib::Vector<TextView> words{};
};

struct Parse final {
    LineManifest& manifest;
    ConversionFailure failure{};
    bool failed{false};
    bool memory{false};
    u32 line{0};
};

bool stop(Parse& p, const ConversionStop reason) noexcept {
    if (!p.failed) {
        p.failure.stop = reason;
        p.failure.line = p.line;
    }
    p.failed = true;
    return false;
}

bool out_of_memory(Parse& p) noexcept {
    p.memory = true;
    p.failed = true;
    return false;
}

template <typename Element>
bool push(Parse& p, stxlib::Vector<Element>& vector, Element element) noexcept {
    if (vector.push(static_cast<Element&&>(element)).failed()) return out_of_memory(p);
    return true;
}

// Words of a record line, split at single spaces.
constexpr usize line_words = 600;

struct Words final {
    TextView word[line_words]{};
    u32 count{0};
};

bool split_words(Parse& p, const TextView line, Words& words) noexcept {
    if (line.data()[0] == ' ' || line.data()[line.count() - 1] == ' ') return stop(p, ConversionStop::not_line_syntax);
    usize start = 0;
    words.count = 0;
    while (start <= line.count()) {
        usize end = start;
        while (end < line.count() && line.data()[end] != ' ') ++end;
        if (end == start) return stop(p, ConversionStop::not_line_syntax);
        if (words.count >= line_words) return stop(p, ConversionStop::not_line_syntax);
        words.word[words.count] = sub_text(line, start, end - start);
        words.count = words.count + 1;
        start = end + 1;
    }
    return true;
}

// `when os X` and `when arch Y`, in either order, at words[first..count).
bool parse_conditions(Parse& p, const Words& words, const u32 first, LineRecord& record) noexcept {
    u32 at = first;
    while (at < words.count) {
        if (words.count - at < 3 || words.word[at] != TextView("when")) return stop(p, ConversionStop::not_line_syntax);
        const TextView slot = words.word[at + 1];
        const TextView value = words.word[at + 2];
        if (slot == TextView("os") && record.os.empty() && vocabulary_index(os_vocabulary, value) != member_unknown) {
            record.os = value;
        } else if (slot == TextView("arch") && record.arch.empty() &&
                   vocabulary_index(arch_vocabulary, value) != member_unknown) {
            record.arch = value;
        } else {
            return stop(p, ConversionStop::not_line_syntax);
        }
        at = at + 3;
    }
    return true;
}

bool block_admits(const BlockKind kind, const LineKind record) noexcept {
    switch (kind) {
    case BlockKind::module:
        return record == LineKind::header || record == LineKind::source || record == LineKind::link ||
               record == LineKind::link_word || record == LineKind::parent || record == LineKind::generate;
    case BlockKind::test:
        return record == LineKind::source || record == LineKind::uses || record == LineKind::data;
    case BlockKind::tool:
        return record == LineKind::source || record == LineKind::uses;
    }
    return false;
}

bool record_kind_of(const TextView word, LineKind& kind) noexcept {
    const TextView names[] = {"header", "source", "link", "link-word", "parent", "uses", "data", "generate"};
    for (u8 i = 0; i < 8; ++i) {
        if (word == names[i]) {
            kind = static_cast<LineKind>(i);
            return true;
        }
    }
    return false;
}

// Step 10: a path the line syntax admitted and 3.1 refuses stops conversion.
bool check_converted_path(Parse& p, const TextView path) noexcept {
    if (!is_path(path)) return stop(p, ConversionStop::hand_repair_path);
    return true;
}

bool parse_record(Parse& p, const Words& words, bool& seen_program) noexcept {
    LineManifest& m = p.manifest;
    const TextView keyword = words.word[0];
    if (keyword == TextView("program")) {
        if (seen_program || words.count != 2 || !is_name(words.word[1])) {
            return stop(p, ConversionStop::not_line_syntax);
        }
        seen_program = true;
        m.program = words.word[1];
        return true;
    }
    if (!seen_program) return stop(p, ConversionStop::not_line_syntax);
    if (keyword == TextView("module") || keyword == TextView("test") || keyword == TextView("tool")) {
        if (words.count != 2 || !is_name(words.word[1])) return stop(p, ConversionStop::not_line_syntax);
        LineBlock block{};
        block.kind = keyword == TextView("module") ? BlockKind::module
                                                   : (keyword == TextView("test") ? BlockKind::test : BlockKind::tool);
        block.name = words.word[1];
        block.first_record = static_cast<u32>(m.records.count());
        block.first_comment = static_cast<u32>(m.comments.count());
        return push(p, m.blocks, block);
    }
    LineKind kind = LineKind::header;
    if (!record_kind_of(keyword, kind) || m.blocks.count() == 0) return stop(p, ConversionStop::not_line_syntax);
    LineBlock& block = m.blocks[m.blocks.count() - 1];
    if (!block_admits(block.kind, kind) || words.count < 2) return stop(p, ConversionStop::not_line_syntax);
    LineRecord record{};
    record.kind = kind;
    record.line = p.line;
    record.text = words.word[1];
    if (kind == LineKind::generate) {
        u32 arrow = 2;
        while (arrow < words.count && words.word[arrow] != TextView("->")) ++arrow;
        if (words.count < 4 || arrow + 1 >= words.count) return stop(p, ConversionStop::not_line_syntax);
        if (!is_reference(record.text) && record.text != TextView("@epochs")) {
            return stop(p, ConversionStop::not_line_syntax);
        }
        record.first_word = static_cast<u32>(m.words.count());
        for (u32 i = 2; i < words.count; ++i) {
            if (i == arrow) continue;
            if (i < arrow && !check_converted_path(p, words.word[i])) return false;
            if (i > arrow && !is_output_name(words.word[i])) return stop(p, ConversionStop::hand_repair_path);
            if (!push(p, m.words, words.word[i])) return false;
        }
        record.input_count = arrow - 2;
        record.output_count = words.count - arrow - 1;
    } else if (kind == LineKind::parent || kind == LineKind::uses) {
        if (words.count != 2 || !is_reference(record.text)) return stop(p, ConversionStop::not_line_syntax);
    } else {
        const bool conditioned = kind == LineKind::source || kind == LineKind::link || kind == LineKind::link_word;
        if (conditioned) {
            if (!parse_conditions(p, words, 2, record)) return false;
        } else if (words.count != 2) {
            return stop(p, ConversionStop::not_line_syntax);
        }
        if (kind != LineKind::link_word && !check_converted_path(p, record.text)) return false;
    }
    if (!push(p, m.records, record)) return false;
    block.record_count = block.record_count + 1;
    return true;
}

bool parse_line_manifest(Parse& p, const View<char> bytes) noexcept {
    if (bytes.count() > manifest_input_limit) {
        p.line = 0;
        return stop(p, ConversionStop::too_large);
    }
    const stxlib::OperationResult<TextView> validated = stxlib::validate_utf8(bytes.data(), bytes.count());
    if (validated.value() == nullptr) {
        const usize offset = (*validated.error()).code();
        p.line = byte_position(bytes, offset).line;
        return stop(p, ConversionStop::not_line_syntax);
    }
    const TextView text = *validated.value();
    LineManifest& m = p.manifest;
    usize position = 0;
    bool seen_program = false;
    Words words{};
    while (position < text.count()) {
        p.line = p.line + 1;
        usize end = position;
        while (end < text.count() && text.data()[end] != '\n') ++end;
        if (end == text.count()) return stop(p, ConversionStop::not_line_syntax); // missing final LF
        const TextView line = sub_text(text, position, end - position);
        position = end + 1;
        if (line.empty()) continue; // blank lines are dropped (step 4)
        if (line.data()[0] == '#') {
            if (m.blocks.count() == 0) {
                if (!push(p, m.lead_comments, line)) return false;
            } else {
                if (!push(p, m.comments, line)) return false;
                LineBlock& block = m.blocks[m.blocks.count() - 1];
                block.comment_count = block.comment_count + 1;
            }
            continue;
        }
        if (!split_words(p, line, words)) return false;
        if (!parse_record(p, words, seen_program)) return false;
    }
    if (!seen_program) return stop(p, ConversionStop::not_line_syntax);
    return true;
}

// --- writing -------------------------------------------------------------------------

struct Out final {
    stxlib::Utf8String& text;
    bool failed{false};
};

void put(Out& o, const TextView piece) noexcept {
    if (o.failed) return;
    if (o.text.append(piece).failed()) o.failed = true;
}

void put_number(Out& o, const u32 value) noexcept {
    char digits[16]{};
    const stxlib::Formatted formatted = stxlib::format_unsigned(stxlib::MutableView<char>(digits), value);
    const TextView* text = formatted.text();
    if (text == nullptr) {
        o.failed = true;
        return;
    }
    put(o, *text);
}

// A basic string with `"` and `\` escaped (step 7).
void put_string(Out& o, const TextView value) noexcept {
    put(o, "\"");
    usize run = 0;
    for (usize i = 0; i < value.count(); ++i) {
        const char c = value.data()[i];
        if (c == '"' || c == '\\') {
            put(o, sub_text(value, run, i - run));
            put(o, c == '"' ? TextView("\\\"") : TextView("\\\\"));
            run = i + 1;
        }
    }
    put(o, sub_text(value, run, value.count() - run));
    put(o, "\"");
}

// The step name of the k-th generate record of module `m` (k from 1).
void put_step_name(Out& o, const TextView module, const u32 k) noexcept {
    put(o, module);
    put(o, "_gen");
    put_number(o, k);
}

// One entry of a list, as step 7 writes it, into `entry`.
bool write_entry(const LineManifest& m, const LineRecord& record, const TextView module, const u32 step,
                 stxlib::Utf8String& entry) noexcept {
    if (entry.assign("").failed()) return false;
    Out o{entry};
    if (record.kind == LineKind::generate) {
        put(o, "{ generated = \"");
        put_step_name(o, module, step);
        put(o, "\" }");
        return !o.failed;
    }
    if (record.os.empty() && record.arch.empty()) {
        put_string(o, record.text);
        return !o.failed;
    }
    put(o, record.kind == LineKind::link_word ? TextView("{ word = ") : TextView("{ path = "));
    put_string(o, record.text);
    put(o, ", when = { ");
    if (!record.os.empty()) {
        put(o, "os = ");
        put_string(o, record.os);
    }
    if (!record.os.empty() && !record.arch.empty()) put(o, ", ");
    if (!record.arch.empty()) {
        put(o, "arch = ");
        put_string(o, record.arch);
    }
    put(o, " } }");
    (void)m;
    return !o.failed;
}

// Step 9: a list of plain strings on one line when that line is at most 100
// bytes; otherwise one entry a line, indented two spaces, each followed by
// a comma.
bool write_list(Out& o, const TextView key, const View<stxlib::Utf8String> entries, const bool all_plain) noexcept {
    if (entries.count() == 0) return true;
    usize single = key.count() + 4 + 1; // `key = [` and `]`
    for (usize i = 0; i < entries.count(); ++i) {
        single = single + entries[i].count();
        if (i > 0) single = single + 2;
    }
    put(o, key);
    put(o, " = [");
    if (all_plain && single <= 100) {
        for (usize i = 0; i < entries.count(); ++i) {
            if (i > 0) put(o, ", ");
            put(o, entries[i].view());
        }
        put(o, "]\n");
        return !o.failed;
    }
    put(o, "\n");
    for (usize i = 0; i < entries.count(); ++i) {
        put(o, "  ");
        put(o, entries[i].view());
        put(o, ",\n");
    }
    put(o, "]\n");
    return !o.failed;
}

bool write_string_list(Out& o, const TextView key, const LineManifest& m, const u32 first, const u32 count) noexcept {
    stxlib::Vector<stxlib::Utf8String> entries{};
    for (u32 i = 0; i < count; ++i) {
        stxlib::Utf8String entry{};
        Out e{entry};
        put_string(e, m.words[first + i]);
        if (e.failed || entries.push(static_cast<stxlib::Utf8String&&>(entry)).failed()) return false;
    }
    return write_list(o, key, entries.view(), true);
}

// The group of step 6 a record belongs to, in the order the keys are written.
u32 group_of(const LineKind kind) noexcept {
    switch (kind) {
    case LineKind::header: return 0;
    case LineKind::source:
    case LineKind::generate: return 1;
    case LineKind::link: return 2;
    case LineKind::link_word: return 3;
    case LineKind::parent:
    case LineKind::uses: return 4;
    case LineKind::data: return 5;
    }
    return 6;
}

constexpr TextView group_keys[] = {"headers", "sources", "link", "link_words", "uses", "data"};

bool write_block(Out& o, const LineManifest& m, const LineBlock& block) noexcept {
    // Step 8: the module's steps, each written before the module.
    u32 step = 0;
    for (u32 r = 0; r < block.record_count; ++r) {
        const LineRecord& record = m.records[block.first_record + r];
        if (record.kind != LineKind::generate) continue;
        step = step + 1;
        put(o, "\n[[target]]\nkind = \"generate\"\nname = \"");
        put_step_name(o, block.name, step);
        put(o, "\"\ntool = ");
        put_string(o, record.text);
        put(o, "\n");
        if (!write_string_list(o, "inputs", m, record.first_word, record.input_count)) return false;
        if (!write_string_list(o, "outputs", m, record.first_word + record.input_count, record.output_count)) {
            return false;
        }
    }
    put(o, "\n[[target]]\nkind = ");
    if (block.kind == BlockKind::module) put(o, "\"library\"");
    if (block.kind == BlockKind::test) put(o, "\"test\"");
    if (block.kind == BlockKind::tool) put(o, "\"tool\"");
    put(o, "\nname = ");
    put_string(o, block.name);
    put(o, "\n");
    for (u32 c = 0; c < block.comment_count; ++c) {
        put(o, m.comments[block.first_comment + c]);
        put(o, "\n");
    }
    for (u32 group = 0; group < 6; ++group) {
        stxlib::Vector<stxlib::Utf8String> entries{};
        bool all_plain = true;
        u32 generated = 0;
        for (u32 r = 0; r < block.record_count; ++r) {
            const LineRecord& record = m.records[block.first_record + r];
            if (record.kind == LineKind::generate) generated = generated + 1;
            if (group_of(record.kind) != group) continue;
            stxlib::Utf8String entry{};
            if (!write_entry(m, record, block.name, generated, entry)) return false;
            const bool plain = record.kind != LineKind::generate && record.os.empty() && record.arch.empty();
            all_plain = all_plain && plain;
            if (entries.push(static_cast<stxlib::Utf8String&&>(entry)).failed()) return false;
        }
        if (!write_list(o, group_keys[group], entries.view(), all_plain)) return false;
    }
    return !o.failed;
}

// Step 8's stop: a step name equal to an existing block name.
bool check_step_names(Parse& p) noexcept {
    const LineManifest& m = p.manifest;
    for (usize b = 0; b < m.blocks.count(); ++b) {
        const LineBlock& block = m.blocks[b];
        u32 step = 0;
        for (u32 r = 0; r < block.record_count; ++r) {
            const LineRecord& record = m.records[block.first_record + r];
            if (record.kind != LineKind::generate) continue;
            step = step + 1;
            stxlib::Utf8String name{};
            Out o{name};
            put_step_name(o, block.name, step);
            if (o.failed) return out_of_memory(p);
            for (usize other = 0; other < m.blocks.count(); ++other) {
                if (m.blocks[other].name == name.view()) {
                    p.line = record.line;
                    return stop(p, ConversionStop::hand_repair_step);
                }
            }
        }
    }
    return true;
}

bool write_manifest(const LineManifest& m, stxlib::Utf8String& text) noexcept {
    Out o{text};
    put(o, "format = 1\n\n[package]\nname = ");
    put_string(o, m.program);
    put(o, "\nkind = \"mir-program\"\n");
    if (m.lead_comments.count() > 0) {
        put(o, "\n");
        for (usize i = 0; i < m.lead_comments.count(); ++i) {
            put(o, m.lead_comments[i]);
            put(o, "\n");
        }
    }
    for (usize b = 0; b < m.blocks.count(); ++b) {
        if (!write_block(o, m, m.blocks[b])) return false;
    }
    return !o.failed;
}

// --- verification (step 11) ------------------------------------------------------------

RecordKind model_kind_of(const LineKind kind) noexcept {
    switch (kind) {
    case LineKind::header: return RecordKind::header;
    case LineKind::source: return RecordKind::source;
    case LineKind::link: return RecordKind::link;
    case LineKind::link_word: return RecordKind::link_word;
    case LineKind::parent: return RecordKind::parent;
    case LineKind::uses: return RecordKind::uses;
    case LineKind::data: return RecordKind::data;
    case LineKind::generate: return RecordKind::generate;
    }
    return RecordKind::data;
}

ModelOs model_os_of(const TextView os) noexcept {
    if (os == TextView("linux")) return ModelOs::os_linux;
    if (os == TextView("macos")) return ModelOs::os_macos;
    if (os == TextView("windows")) return ModelOs::os_windows;
    return ModelOs::any;
}

ModelArch model_arch_of(const TextView arch) noexcept {
    if (arch == TextView("x86_64")) return ModelArch::arch_x86_64;
    if (arch == TextView("aarch64")) return ModelArch::arch_aarch64;
    return ModelArch::any;
}

bool records_equal(const LineManifest& m, const LineRecord& line, const ProgramModel& model,
                   const ModelRecord& record) noexcept {
    if (model_kind_of(line.kind) != record.kind) return false;
    if (line.kind == LineKind::generate) {
        const ModelStep& step = model.steps()[record.step];
        if (step.tool != line.text || step.input_count != line.input_count || step.output_count != line.output_count) {
            return false;
        }
        for (u32 i = 0; i < line.input_count + line.output_count; ++i) {
            const u32 at = i < line.input_count ? step.first_input + i : step.first_output + (i - line.input_count);
            if (model.step_words()[at] != m.words[line.first_word + i]) return false;
        }
        return step.literal_count == 0;
    }
    const bool equal = line.text == record.text && model_os_of(line.os) == record.os &&
                       model_arch_of(line.arch) == record.arch;
    return equal;
}

} // namespace

ConversionRead convert_line_manifest_t::operator()(const View<char> line_manifest) const noexcept {
    LineManifest manifest{};
    Parse p{manifest};
    if (!parse_line_manifest(p, line_manifest) || !check_step_names(p)) {
        if (p.memory) return ConversionRead::from_fault(manifest_fault(stxlib::ErrorKind::out_of_memory));
        return ConversionRead::from_failure(p.failure);
    }
    stxlib::Utf8String text{};
    if (!write_manifest(manifest, text)) {
        return ConversionRead::from_fault(manifest_fault(stxlib::ErrorKind::out_of_memory));
    }
    return ConversionRead::from_document(static_cast<stxlib::Utf8String&&>(text));
}

stxlib::OperationResult<Verification> verify_conversion_t::operator()(const View<char> line_manifest,
                                                                      const View<char> converted) const noexcept {
    Verification verification{};
    LineManifest manifest{};
    Parse p{manifest};
    if (!parse_line_manifest(p, line_manifest)) {
        if (p.memory) {
            return stxlib::OperationResult<Verification>::failure(manifest_fault(stxlib::ErrorKind::out_of_memory));
        }
        verification.outcome = VerificationOutcome::unreadable;
        return stxlib::OperationResult<Verification>::success(static_cast<Verification&&>(verification));
    }
    const ManifestRead read = read_manifest(converted);
    const ManifestDocument* document = read.document();
    if (document == nullptr) {
        if (read.fault() != nullptr) return stxlib::OperationResult<Verification>::failure(*read.fault());
        verification.outcome = VerificationOutcome::unreadable;
        return stxlib::OperationResult<Verification>::success(static_cast<Verification&&>(verification));
    }
    stxlib::OperationResult<ProgramModel> modelled = read_program_model((*document).canonical());
    const ProgramModel* model = modelled.value();
    if (model == nullptr) {
        verification.outcome = VerificationOutcome::unreadable;
        return stxlib::OperationResult<Verification>::success(static_cast<Verification&&>(verification));
    }
    verification.outcome = VerificationOutcome::equal;
    const bool same_shape = (*model).program() == manifest.program && (*model).blocks().count() == manifest.blocks.count();
    for (usize b = 0; b < manifest.blocks.count(); ++b) {
        const LineBlock& line_block = manifest.blocks[b];
        bool differs = !same_shape;
        bool moved = false;
        if (!differs) {
            const ModelBlock& block = (*model).blocks()[b];
            differs = block.kind != line_block.kind || block.name != line_block.name ||
                      block.record_count != line_block.record_count;
            // The line records regrouped in 3.12's order, compared one for
            // one; a block whose input order was not already grouped moves
            // its epoch.
            u32 position = 0;
            u32 last_group = 0;
            for (u32 group = 0; group < 6 && !differs; ++group) {
                for (u32 r = 0; r < line_block.record_count && !differs; ++r) {
                    const LineRecord& line = manifest.records[line_block.first_record + r];
                    if (group_of(line.kind) != group) continue;
                    const ModelRecord& record = (*model).records()[block.first_record + position];
                    differs = !records_equal(manifest, line, *model, record);
                    position = position + 1;
                }
            }
            for (u32 r = 0; r < line_block.record_count; ++r) {
                const u32 group = group_of(manifest.records[line_block.first_record + r].kind);
                if (group < last_group) moved = true;
                last_group = group;
            }
        }
        u32 index = static_cast<u32>(b);
        if (differs) {
            verification.outcome = VerificationOutcome::models_differ;
            verification.blocks.clear();
            if (verification.blocks.push(static_cast<u32&&>(index)).failed()) {
                return stxlib::OperationResult<Verification>::failure(manifest_fault(stxlib::ErrorKind::out_of_memory));
            }
            return stxlib::OperationResult<Verification>::success(static_cast<Verification&&>(verification));
        }
        if (moved) {
            verification.outcome = VerificationOutcome::epochs_move;
            if (verification.blocks.push(static_cast<u32&&>(index)).failed()) {
                return stxlib::OperationResult<Verification>::failure(manifest_fault(stxlib::ErrorKind::out_of_memory));
            }
        }
    }
    return stxlib::OperationResult<Verification>::success(static_cast<Verification&&>(verification));
}

} // namespace mir::boot
