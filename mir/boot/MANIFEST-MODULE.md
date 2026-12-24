# MIR.Boot `manifest`: the one reader of format 1

The module is the part of `planning/MANIFEST.md` that sections 0 and 10 give to MIR.Boot. It is written to that specification at notes 6b2ecf5, which is 1.5 as the Coordinator ruled R17's readings, with section 4a. It is written on STXlib under FOUNDATION.md's rules. Nothing in it reads a file: every entry is a pure function of bytes. Layer 3 (3.15) is the engine's and is not here. Nothing here has been compiled.

## What it holds

| File | Contents |
|---|---|
| `include/mir/boot/manifest.hpp` | The public interface: the classes of 1.5 and 3.14 and their names; `Keypath`; `ManifestFailure`; the `ErrorRecord` of a failure and its one-line rendering; `ReadResult` (exactly one of document, failure and fault); `read_manifest` (bytes to canonical document) and `read_manifest_tree` (R17's plain tree to canonical document); `write_plain_tree`; the policy table (`read_policy_table`, `PolicyRow` slot masks); the `mir-program` model (`read_program_model`); the conversion (`convert_line_manifest`, `verify_conversion`) |
| `src/manifest_internal.hpp` | The private contracts between the sources: the four request wrappers, positions, the word and path rules of 3.1 as named predicates, the vocabularies, `FailureBuilder` (the keypath stack and the first failure), and the access structs |
| `src/manifest_requests.cpp` | The only uses of R16, R17 (with J2) and R18, one function each |
| `src/manifest_common.cpp` | Class names, failure records, rendering, `Keypath`, byte positions, text and word rules, vocabularies, the failure builder, tree queries |
| `src/manifest_schema.cpp` | P0 and P1 of 3.14, in the order of its tables |
| `src/manifest_normalize.cpp` | N1 to N4 of 2.5; the reader's entry points; the plain-tree writer |
| `src/manifest_policy.cpp` | Section 4a: its schema, its canonical form, and its rows as masks and words |
| `src/manifest_model.cpp` | 3.12's model read from canonical JSON, with the fixed record order |
| `src/manifest_convert.cpp` | Section 9, steps 1 to 10, and step 11's verification |
| `tests/manifest_test.cpp` | Runs the corpus through the module |
| `tests/manifest/` | The conformance corpus. Its format is in `tests/manifest/README`. `cases.txt` lists every case, and `syntax-cases.txt` lists the syntax cases shared with STXlib as R17's tests |
| `tests/manifest/converted/` | Each existing `mir.manifest` (MIR.Core's on `mir/boot`, and the seedbuild fixtures), copied as `<name>.manifest`, with the `mir.toml` section 9 makes of it as `<name>.toml`. No manifest is replaced |
| `policy.toml` | The policy table of 4a: seedbuild.cpp's rows as of eaaf2bd. Its canonical form is the case `policy-ok-table` |

**Bounded work.** P0 runs over the schema's rule graph. `check_table` and `check_value` call each other along that graph, which is acyclic, so the deepest chain is six frames whatever the input. The current keypath is an `InlineVector` of 12 segments. P1, normalization, the plain-tree writer (an explicit stack of 10 frames) and the model use `HashTextIndex`, `OrderedTextIndex`, `Vector` and `InlineVector`, all on STXlib's allocator. No function recurses over data.

## The interfaces assumed of the requests

Each request is used in exactly one function of `src/manifest_requests.cpp`. The names follow MANIFEST.md 10.2; where STXlib's integrator settles other names, only that file changes.

**R17 (S1), the surface reader.** Header `stxlib/json_toml.hpp`.

- The error enumeration `enum class JsonTomlError : u8` holds `none` and every enumerator of 10.2's table (with `expected_bracket`), plus `invalid_limits`, `out_of_memory`, `block_too_small`, `misuse` and `internal`.
- The limits are `struct JsonTomlLimits { usize input_bytes; usize line_bytes; usize key_bytes; usize string_bytes; u32 depth; u32 elements; u32 members; u32 values; }`.
- The version line is `struct JsonTomlVersion { TextView key; View<u64> accepted; }`.
- A failure is `struct JsonTomlFailure { JsonTomlError error; JsonPosition position; }`.
- The result is `class JsonTomlReadResult`, with `document() &` giving `JsonDocument*` and `failure() const&` giving `const JsonTomlFailure*`, in the manner of `JsonReadResult`.
- The read is `json_toml_read(View<char>, const JsonTomlLimits&, const JsonTomlVersion&)`.

**J2, positions.** `JsonPosition JsonDocument::position(JsonRef value) const noexcept` and `JsonPosition JsonDocument::name_position(JsonRef member_value) const noexcept`. Only `byte_offset` is used: the module computes line and byte column itself, as FOUNDATION.md ruling 25 says (J3 is not requested).

**R16 (M1), the member-set check.**

- A name in the set is `struct JsonMemberName { TextView name; bool required; }`.
- The unknown marker is `inline constexpr u32 json_member_unknown`.
- The answer is `struct JsonMemberCheck { u32 members; u32 absent; }`.
- The check is `json_check_members(const JsonDocument&, JsonRef object, View<JsonMemberName> names, MutableView<u32> member_names, MutableView<u32> absent_required)`.
  - It writes, for each member in document order, the index of its name or `json_member_unknown`.
  - It writes the indices of the absent required names in the set's order, and returns both counts.

**R18 (W1), canonical writing.** `enum class JsonWriterMode : u8 { ordinary, canonical }` and the constructor `JsonWriter(Utf8String& output, usize byte_limit, JsonWriterMode mode)`. A key out of order is `invalid_argument`, and the byte limit gives `limit_exceeded`.

**MIR.Core's test runner.** `tests/manifest_test.cpp` is written against the runner interface of MIR.Core's brief, section 4.1 (`Test&`, `TestCase {name, function}`, a `View<TestCase>` per source, `MIR_CHECK`), because FOUNDATION.md has that runner rewritten onto STXlib. It does not use today's `mir/core/include/mir/core/test.hpp`, whose types are MIR.Core's own (`Bytes`, `Span`). It also assumes `note(Test&, TextView)`, today's `note` retyped. The corpus reaches the test as data under `MIR_TEST_DATA` (`tests/manifest/**`). No manifest declares the test yet, since MIR.Boot has none.

## Readings the module and corpus take where the specification leaves a choice

- **A workspace manifest's other sections** are `unknown-section`.
- **Root sections:** `unknown-section` and `mir-program-forbids` are reported at the section's name. R17 places that name at its first header's key (1.5, the ruled position of a header member).
- **Exactly one of `branch`, `tag` and `rev`:**
  - none is `missing-key` named `branch`, at the dependency's `{`;
  - two are `conflicting-keys` at the later key.
- **Other conflicting keys** are reported at the later of the two keys. A shared library without `exports` is `missing-key`. `exports` or `abi_version` on a library that is not shared is `conflicting-keys`.
- **Feature values:** a feature's `default` outside its `values`, and more than 64 values, are reported after the table's keys.
  - A `when` feature of the wrong type, or naming a value the feature does not declare, is `bad-condition`. It is found in P1 step 2, where the declaration is known.
  - A profile's feature of the wrong type or value is `bad-value`.
- **Run names** repeated within a test of more than one run are `duplicate-value` at the later run's name. Two unnamed runs repeat `""`.
- **`source-in-include`** applies in every kind to path and tree entries of `sources`, `link` and `data` at or under `include`.
- **Canonical key order** governs the order of C7's checks and of P1 step 4's walk over one target's lists. That order is data, headers, internal_headers, link, sources, then system_headers.files.
- **Step inputs:** an input named twice in one step is `duplicate-path`, after the package-wide paths of P1 step 4.
- **`unowned-output`** covers a `mir-program` step whose owner is not a library. It is reported at the step's header.
- **Generated entries:** a `generated`, `fragment` or `output` naming a later step is `declared-later`, and one naming no step is `unknown-step`, both at that member's value.
- **`unknown-dependency` is not checked by the reader.** A workspace member may name a sibling as a qualifier without a dependency (3.3), and the reader does not see the workspace. Every qualifier and profile dependency key is left to layer 3, apart from `qualified-own-package`. P1 step 2 lists the class; it cannot be decided from one manifest's bytes.
- **`canonical-too-large`** cannot be reached by any manifest of at most 1 MiB under the schema counts, so it has no case.
- **The line syntax** has no literals for `generate`, the same as seedbuild v2's parser. Section 9 writes none, and an `@epochs` step cannot be converted from it.

## What was not checked

- **Nothing was compiled, run or reviewed by a compiler.** The interfaces of R16, R17, J2 and R18 are assumptions; STXlib's own names will differ. These STXlib behaviours are taken from the headers alone:
  - `JsonDocument::member` on an object whose name is a `TextView` literal;
  - `first_child` and `next_sibling` over object members;
  - `element` on arrays;
  - `OrderedTextIndex::after`;
  - `Buffer` assignment from `take_value`.
- **The corpus's expected outputs were derived by hand** from the specification and written by scratch scripts, with no reader to produce them:
  - the canonical bytes of 7.2 to 7.4 are the specification's own hand derivation;
  - no identity (2.6) was computed;
  - the TOML oracle of 1.6 has not run.
- **7.1's input differs from today's `mir/core/mir.manifest`.** Its last lead comment and its tool `core` are not in the file on `mir/boot`. `converted/core.toml` is converted from the file as it is.
- **Not in this module yet:** the identities of 2.6 (BLAKE3 is not on `mir/requests`) and the canonical-JSON parser of 2.7, with its cases. The piece does not name them; 10.3 gives both to this module.
