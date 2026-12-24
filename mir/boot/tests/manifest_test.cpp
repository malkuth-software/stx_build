// The conformance corpus (planning/MANIFEST.md 10.4) run through the
// manifest module: every case of tests/manifest/cases.txt, every policy
// case among them, and every conversion case of tests/manifest/converted/.
//
// Runner: MIR.Core's `test`, at the interface MIR.Core's brief (section 4.1)
// states for its rewrite onto STXlib, which FOUNDATION.md orders: a test is
// a named function taking a Test&; a source exports one constant array of
// TestCase {name, function} as a View<TestCase>; MIR_CHECK(test, condition)
// records a failure at its Site and continues. note(test, text) is assumed
// as today's header has it, retyped onto TextView. The corpus is delivered
// as test data, under its manifest-relative paths (tests/manifest/...) in
// the folder MIR_TEST_DATA names.

#include "mir/boot/manifest.hpp"
#include "mir/core/test.hpp"

#include "stxlib/buffer.hpp"
#include "stxlib/environment.hpp"
#include "stxlib/files.hpp"
#include "stxlib/path.hpp"
#include "stxlib/search.hpp"
#include "stxlib/text.hpp"

namespace mir::boot::tests {

namespace {

using mir::core::Test;
using stxlib::OperationResult;
using stxlib::TextView;
using stxlib::Utf8String;
using stxlib::usize;
using stxlib::u32;
using stxlib::View;

constexpr usize case_limit = 2 * 1048576;

// A case file's bytes: MIR_TEST_DATA/<relative>.
struct CaseFile final {
    bool present{false};
    stxlib::Buffer<stxlib::Byte> bytes{};
};

bool read_case(const TextView relative, CaseFile& file) noexcept {
    OperationResult<Utf8String> data = stxlib::read_variable("MIR_TEST_DATA", 4096);
    if (data.value() == nullptr) return false;
    Utf8String path{};
    const bool built = path.assign((*data.value()).view()).succeeded() && path.append("/").succeeded() &&
                       path.append(relative).succeeded();
    if (!built) return false;
    OperationResult<stxlib::Path> parsed = stxlib::Path::parse(path.view());
    if (parsed.value() == nullptr) return false;
    OperationResult<stxlib::Buffer<stxlib::Byte>> read = stxlib::read_file(*parsed.value(), case_limit);
    if (read.value() == nullptr) return false;
    file.bytes = static_cast<OperationResult<stxlib::Buffer<stxlib::Byte>>&&>(read).take_value();
    file.present = true;
    return true;
}

// The bytes as chars: a representation view, same size and alignment.
View<char> chars_of(const CaseFile& file) noexcept {
    const View<stxlib::Byte> bytes = file.bytes.view();
    const View<char> chars(reinterpret_cast<const char*>(bytes.data()), bytes.count());
    return chars;
}

bool bytes_equal(const View<char> left, const TextView right) noexcept {
    if (left.count() != right.count()) return false;
    for (usize i = 0; i < left.count(); ++i) {
        if (left[i] != right.data()[i]) return false;
    }
    return true;
}

// A text built from pieces; empty on exhaustion, which fails the check.
struct Name final {
    Utf8String text{};
    bool add(const TextView piece) noexcept { return text.append(piece).succeeded(); }
};

// The words of one line: up to four.
struct ExpectLine final {
    TextView words[4]{};
    u32 count{0};
};

void split_expect(const View<char> bytes, ExpectLine& line) noexcept {
    const OperationResult<TextView> text = stxlib::validate_utf8(bytes.data(), bytes.count());
    if (text.value() == nullptr) return;
    const TextView all = *text.value();
    usize start = 0;
    for (usize i = 0; i <= all.count() && line.count < 4; ++i) {
        const bool end = i == all.count() || all.data()[i] == ' ' || all.data()[i] == '\n';
        if (!end) continue;
        if (i > start) {
            const OperationResult<TextView> word = stxlib::validate_utf8(all.data() + start, i - start);
            if (word.value() != nullptr) {
                line.words[line.count] = *word.value();
                line.count = line.count + 1;
            }
        }
        start = i + 1;
        if (i < all.count() && all.data()[i] == '\n') break;
    }
}

// "<line>:<column>" of a failure, for comparison with the .expect word.
bool position_text(const mir::boot::ManifestFailure& failure, Utf8String& text) noexcept {
    Utf8String line{};
    if (!mir::boot::render_manifest_failure("", failure, line).succeeded()) return false;
    // The rendering is ":<line>:<column>: <class>..." for an empty file name.
    const TextView view = line.view();
    usize end = 1;
    u32 colons = 0;
    while (end < view.count()) {
        if (view.data()[end] == ':') {
            colons = colons + 1;
            if (colons == 2) break;
        }
        end = end + 1;
    }
    const OperationResult<TextView> piece = stxlib::validate_utf8(view.data() + 1, end - 1);
    if (piece.value() == nullptr) return false;
    return text.assign(*piece.value()).succeeded();
}

template <typename Read>
void check_failure(Test& test, const Read& read, const ExpectLine& expect, const TextView stem) noexcept {
    const mir::boot::ManifestFailure* failure = read.failure();
    MIR_CHECK(test, failure != nullptr);
    if (failure == nullptr) {
        mir::core::note(test, stem);
        return;
    }
    const bool same_class = mir::boot::manifest_class_name((*failure).error_class) == expect.words[1];
    const TextView keypath = (*failure).keypath.empty() ? TextView("-") : (*failure).keypath.view();
    const bool same_keypath = keypath == expect.words[2];
    Utf8String position{};
    const bool same_position = position_text(*failure, position) && position.view() == expect.words[3];
    MIR_CHECK(test, same_class && same_keypath && same_position);
    if (!(same_class && same_keypath && same_position)) mir::core::note(test, stem);
}

void run_case(Test& test, const TextView stem) noexcept {
    Name base{};
    if (!base.add("tests/manifest/") || !base.add(stem)) {
        MIR_CHECK(test, false);
        return;
    }
    Name toml_name{};
    Name expect_name{};
    const bool named = toml_name.add(base.text.view()) && toml_name.add(".toml") &&
                       expect_name.add(base.text.view()) && expect_name.add(".expect");
    CaseFile toml{};
    CaseFile expect{};
    MIR_CHECK(test, named && read_case(toml_name.text.view(), toml) && read_case(expect_name.text.view(), expect));
    if (!toml.present || !expect.present) {
        mir::core::note(test, stem);
        return;
    }
    ExpectLine line{};
    split_expect(chars_of(expect), line);
    const bool policy = stxlib::starts_with(stem, "policy-");
    const bool valid = line.count == 1 && line.words[0] == TextView("ok");
    if (!valid) MIR_CHECK(test, line.count == 4 && line.words[0] == TextView("error"));
    if (policy) {
        const mir::boot::PolicyRead read = mir::boot::read_policy_table(chars_of(toml));
        if (!valid) {
            check_failure(test, read, line, stem);
            return;
        }
        const mir::boot::PolicyTable* table = read.document();
        MIR_CHECK(test, table != nullptr);
        if (table == nullptr) {
            mir::core::note(test, stem);
            return;
        }
        Name json_name{};
        CaseFile json{};
        const bool loaded = json_name.add(base.text.view()) && json_name.add(".json") &&
                            read_case(json_name.text.view(), json);
        const bool equal = loaded && bytes_equal(chars_of(json), (*table).canonical());
        MIR_CHECK(test, equal);
        if (!equal) mir::core::note(test, stem);
        return;
    }
    const mir::boot::ManifestRead read = mir::boot::read_manifest(chars_of(toml));
    if (!valid) {
        check_failure(test, read, line, stem);
        return;
    }
    const mir::boot::ManifestDocument* document = read.document();
    MIR_CHECK(test, document != nullptr);
    if (document == nullptr) {
        mir::core::note(test, stem);
        return;
    }
    Name json_name{};
    Name plain_name{};
    CaseFile json{};
    CaseFile plain{};
    const bool loaded = json_name.add(base.text.view()) && json_name.add(".json") &&
                        plain_name.add(base.text.view()) && plain_name.add(".plain.json") &&
                        read_case(json_name.text.view(), json) && read_case(plain_name.text.view(), plain);
    Utf8String plain_written{};
    const bool wrote = mir::boot::write_plain_tree((*document).plain_tree(), plain_written).succeeded();
    const bool canonical_equal = loaded && bytes_equal(chars_of(json), (*document).canonical());
    const bool plain_equal = loaded && wrote && bytes_equal(chars_of(plain), plain_written.view());
    MIR_CHECK(test, canonical_equal && plain_equal);
    if (!(canonical_equal && plain_equal)) mir::core::note(test, stem);
    if ((*document).kind() == mir::boot::ManifestKind::mir_program) {
        const OperationResult<mir::boot::ProgramModel> model = mir::boot::read_program_model((*document).canonical());
        MIR_CHECK(test, model.succeeded());
    }
}

// Calls `run` for each stem of a list file, one per line.
using CaseRunner = void (*)(Test& test, TextView stem);

void run_list(Test& test, const TextView list, const CaseRunner run) noexcept {
    CaseFile file{};
    MIR_CHECK(test, read_case(list, file));
    if (!file.present) return;
    const View<char> bytes = chars_of(file);
    usize start = 0;
    for (usize i = 0; i < bytes.count(); ++i) {
        if (bytes[i] != '\n') continue;
        const OperationResult<TextView> stem = stxlib::validate_utf8(bytes.data() + start, i - start);
        if (stem.value() != nullptr && !(*stem.value()).empty()) run(test, *stem.value());
        start = i + 1;
    }
}

void corpus(Test& test) noexcept { run_list(test, "tests/manifest/cases.txt", run_case); }

void run_conversion(Test& test, const TextView stem) noexcept {
    Name base{};
    Name input_name{};
    Name output_name{};
    const bool named = base.add("tests/manifest/converted/") && base.add(stem) &&
                       input_name.add(base.text.view()) && input_name.add(".manifest") &&
                       output_name.add(base.text.view()) && output_name.add(".toml");
    CaseFile input{};
    CaseFile output{};
    MIR_CHECK(test, named && read_case(input_name.text.view(), input) && read_case(output_name.text.view(), output));
    if (!input.present || !output.present) return;
    const mir::boot::ConversionRead converted = mir::boot::convert_line_manifest(chars_of(input));
    const Utf8String* text = converted.document();
    const bool equal = text != nullptr && bytes_equal(chars_of(output), (*text).view());
    MIR_CHECK(test, equal);
    if (!equal) mir::core::note(test, stem);
    const OperationResult<mir::boot::Verification> verified =
        mir::boot::verify_conversion(chars_of(input), chars_of(output));
    const mir::boot::Verification* verification = verified.value();
    const bool sound = verification != nullptr &&
                       ((*verification).outcome == mir::boot::VerificationOutcome::equal ||
                        (*verification).outcome == mir::boot::VerificationOutcome::epochs_move);
    MIR_CHECK(test, sound);
    if (!sound) mir::core::note(test, stem);
}

void conversions(Test& test) noexcept { run_list(test, "tests/manifest/converted/cases.txt", run_conversion); }

const mir::core::TestCase cases[] = {
    {"manifest.corpus", corpus},
    {"manifest.conversion", conversions},
};

} // namespace

extern const View<mir::core::TestCase> manifest_tests;
const View<mir::core::TestCase> manifest_tests(cases);

} // namespace mir::boot::tests
