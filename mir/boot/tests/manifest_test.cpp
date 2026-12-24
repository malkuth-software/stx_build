// The conformance corpus (planning/MANIFEST.md 10.4) run through the
// manifest module: every case of tests/manifest/cases.txt (policy cases
// among them), the conversion cases of converted/, the canonical-JSON,
// lock and fragment cases of canonical/, lock/ and fragment/, the identities
// of identities.txt, and the writer of `seedbuild lock --stxlib`.
//
// Admission: an identity, and a lock case whose input carries digests, is
// admitted only once tests/manifest/identities.sh has written its digests
// with b3sum (identities.txt, lock/<stem>.json); a `-` or a missing input is
// noted and not checked, and an admitted one must equal the module's.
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
#include "stxlib/numeric_text.hpp"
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

// --- canonical documents, locks and fragments ---------------------------------------

// The context of every lock case: row 0 of the corpus, the root of stx_build.
constexpr TextView row0_url = "https://github.com/malkuth-software/stxlib";
constexpr TextView row0_branch = "mir/requests";

mir::boot::ProgramTableRow0 corpus_row0() noexcept {
    mir::boot::ProgramTableRow0 row{};
    row.url = row0_url;
    row.branch = row0_branch;
    return row;
}

mir::boot::LockExpectation corpus_expectation(Test& test) noexcept {
    mir::boot::LockExpectation expectation{};
    expectation.stx_build_root = true;
    expectation.row0 = corpus_row0();
    const OperationResult<mir::boot::Identity> declared = mir::boot::implicit_declared(corpus_row0());
    MIR_CHECK(test, declared.succeeded());
    if (declared.value() != nullptr) expectation.declared = *declared.value();
    return expectation;
}

// The class word of an .expect line: `<class>` or `fragment-invalid:<inner>`.
bool class_matches(const mir::boot::ManifestFailure& failure, const TextView word) noexcept {
    Utf8String expected{};
    if (!expected.assign(mir::boot::manifest_class_name(failure.error_class)).succeeded()) return false;
    if (failure.error_class == mir::boot::ManifestClass::fragment_invalid) {
        const bool built = expected.append(":").succeeded() &&
                           expected.append(mir::boot::manifest_class_name(failure.inner_class)).succeeded();
        if (!built) return false;
    }
    return expected.view() == word;
}

template <typename Read>
void check_canonical_failure(Test& test, const Read& read, const ExpectLine& expect, const TextView stem) noexcept {
    const mir::boot::ManifestFailure* failure = read.failure();
    MIR_CHECK(test, failure != nullptr);
    if (failure == nullptr) {
        mir::core::note(test, stem);
        return;
    }
    const TextView keypath = (*failure).keypath.empty() ? TextView("-") : (*failure).keypath.view();
    Utf8String position{};
    const bool same = class_matches(*failure, expect.words[1]) && keypath == expect.words[2] &&
                      position_text(*failure, position) && position.view() == expect.words[3];
    MIR_CHECK(test, same);
    if (!same) mir::core::note(test, stem);
}

// Reads <directory>/<stem><extension> and <directory>/<stem>.expect.
bool read_pair(const TextView directory, const TextView stem, const TextView extension, CaseFile& input,
               ExpectLine& line) noexcept {
    Name input_name{};
    Name expect_name{};
    const bool named = input_name.add(directory) && input_name.add(stem) && input_name.add(extension) &&
                       expect_name.add(directory) && expect_name.add(stem) && expect_name.add(".expect");
    CaseFile expect{};
    if (!named || !read_case(expect_name.text.view(), expect)) return false;
    split_expect(chars_of(expect), line);
    return read_case(input_name.text.view(), input);
}

void run_canonical(Test& test, const TextView stem) noexcept {
    CaseFile input{};
    ExpectLine line{};
    MIR_CHECK(test, read_pair("tests/manifest/canonical/", stem, ".json", input, line));
    if (!input.present) return;
    const mir::boot::CanonicalRead read = mir::boot::read_canonical(chars_of(input));
    if (line.count == 1) {
        MIR_CHECK(test, read.document() != nullptr);
        return;
    }
    check_canonical_failure(test, read, line, stem);
}

void run_lock(Test& test, const TextView stem) noexcept {
    CaseFile input{};
    ExpectLine line{};
    if (!read_pair("tests/manifest/lock/", stem, ".json", input, line)) {
        mir::core::note(test, "not admitted (identities.sh has not written its digests):");
        mir::core::note(test, stem);
        return;
    }
    const mir::boot::LockExpectation expectation = corpus_expectation(test);
    const mir::boot::LockRead read = mir::boot::read_lock(chars_of(input), expectation);
    if (line.count == 1) {
        const mir::boot::LockDocument* lock = read.document();
        MIR_CHECK(test, lock != nullptr);
        if (lock == nullptr) {
            mir::core::note(test, stem);
            return;
        }
        // Reading step 5 against the entry: a fetched tree at another
        // revision, or whose manifest has another identity, is lock-mismatch.
        mir::boot::Identity other{};
        mir::boot::ManifestFailure failure{};
        const bool matched = mir::boot::check_fetched(*lock, row0_url, "0123456789abcdef0123456789abcdef01234567",
                                                      "stxlib", other, failure);
        MIR_CHECK(test, !matched && failure.error_class == mir::boot::ManifestClass::lock_mismatch);
        mir::boot::Identity recorded{};
        for (usize i = 0; i < mir::boot::identity_bytes; ++i) recorded.bytes[i] = 0x11;
        const bool fetched = mir::boot::check_fetched(*lock, row0_url, "0123456789abcdef0123456789abcdef01234567",
                                                      "stxlib", recorded, failure);
        MIR_CHECK(test, fetched);
        const bool moved = mir::boot::check_fetched(*lock, row0_url, "fedcba9876543210fedcba9876543210fedcba98",
                                                    "stxlib", recorded, failure);
        MIR_CHECK(test, !moved && failure.error_class == mir::boot::ManifestClass::lock_mismatch);
        return;
    }
    check_canonical_failure(test, read, line, stem);
}

void run_fragment(Test& test, const TextView stem) noexcept {
    CaseFile input{};
    ExpectLine line{};
    MIR_CHECK(test, read_pair("tests/manifest/fragment/", stem, ".json", input, line));
    if (!input.present) return;
    const mir::boot::CanonicalRead read = mir::boot::read_fragment(chars_of(input));
    if (line.count == 1) {
        MIR_CHECK(test, read.document() != nullptr);
        return;
    }
    check_canonical_failure(test, read, line, stem);
}

void canonical_documents(Test& test) noexcept {
    run_list(test, "tests/manifest/canonical/cases.txt", run_canonical);
    run_list(test, "tests/manifest/lock/cases.txt", run_lock);
    run_list(test, "tests/manifest/fragment/cases.txt", run_fragment);
}

// --- identities ---------------------------------------------------------------------------

// One line of identities.txt: `<stem> <kind> <index> <digest>`.
void run_identity_line(Test& test, const ExpectLine& line) noexcept {
    if (line.words[3] == TextView("-")) {
        mir::core::note(test, "not admitted (no b3sum digest yet):");
        mir::core::note(test, line.words[0]);
        return;
    }
    Name toml_name{};
    CaseFile toml{};
    const bool named = toml_name.add("tests/manifest/") && toml_name.add(line.words[0]) && toml_name.add(".toml");
    MIR_CHECK(test, named && read_case(toml_name.text.view(), toml));
    if (!toml.present) return;
    mir::boot::Identity identity{};
    bool computed = false;
    if (line.words[1] == TextView("policy")) {
        const mir::boot::PolicyRead read = mir::boot::read_policy_table(chars_of(toml));
        if (read.document() != nullptr) {
            identity = mir::boot::policy_identity(*read.document());
            computed = true;
        }
    } else {
        const mir::boot::ManifestRead read = mir::boot::read_manifest(chars_of(toml));
        const mir::boot::ManifestDocument* document = read.document();
        if (document != nullptr && line.words[1] == TextView("manifest")) {
            identity = mir::boot::manifest_identity(*document);
            computed = true;
        }
        if (document != nullptr && line.words[1] == TextView("target")) {
            stxlib::Vector<mir::boot::Identity> identities{};
            const stxlib::Parsed<stxlib::u64> index = stxlib::parse_unsigned(line.words[2]);
            const bool listed = mir::boot::target_identities(*document, identities).succeeded();
            if (listed && index.value() != nullptr && *index.value() < identities.count()) {
                identity = identities[static_cast<usize>(*index.value())];
                computed = true;
            }
        }
    }
    Utf8String hex{};
    const bool equal = computed && mir::boot::append_identity_hex(identity, hex).succeeded() &&
                       hex.view() == line.words[3];
    MIR_CHECK(test, equal);
    if (!equal) mir::core::note(test, line.words[0]);
}

void identities(Test& test) noexcept {
    CaseFile file{};
    MIR_CHECK(test, read_case("tests/manifest/identities.txt", file));
    if (!file.present) return;
    const View<char> bytes = chars_of(file);
    usize start = 0;
    for (usize i = 0; i < bytes.count(); ++i) {
        if (bytes[i] != '\n') continue;
        ExpectLine line{};
        split_expect(View<char>(bytes.data() + start, i - start + 1), line);
        if (line.count == 4) run_identity_line(test, line);
        start = i + 1;
    }
}

// The writer of `seedbuild lock --stxlib`: its bytes equal lock-writer-stxlib
// (once identities.sh has written it), and the reader accepts them.
void stxlib_lock_writer(Test& test) noexcept {
    mir::boot::Identity manifest{};
    for (usize i = 0; i < mir::boot::identity_bytes; ++i) manifest.bytes[i] = 0x11;
    Utf8String lock{};
    const bool written = mir::boot::write_stxlib_lock(corpus_row0(), "0123456789abcdef0123456789abcdef01234567",
                                                      "stxlib", manifest, lock)
                             .succeeded();
    MIR_CHECK(test, written);
    if (!written) return;
    const View<char> bytes(lock.view().data(), lock.view().count());
    const mir::boot::LockRead read = mir::boot::read_lock(bytes, corpus_expectation(test));
    MIR_CHECK(test, read.document() != nullptr);
    CaseFile expected{};
    if (!read_case("tests/manifest/lock/lock-writer-stxlib.json", expected)) {
        mir::core::note(test, "not admitted (identities.sh has not written lock-writer-stxlib.json)");
        return;
    }
    MIR_CHECK(test, bytes_equal(chars_of(expected), lock.view()));
    Utf8String refused{};
    const bool bad_revision =
        mir::boot::write_stxlib_lock(corpus_row0(), "XYZ", "stxlib", manifest, refused).failed();
    MIR_CHECK(test, bad_revision);
}

const mir::core::TestCase cases[] = {
    {"manifest.corpus", corpus},
    {"manifest.conversion", conversions},
    {"manifest.canonical", canonical_documents},
    {"manifest.identities", identities},
    {"manifest.lock_writer", stxlib_lock_writer},
};

} // namespace

extern const View<mir::core::TestCase> manifest_tests;
const View<mir::core::TestCase> manifest_tests(cases);

} // namespace mir::boot::tests
