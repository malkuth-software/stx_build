# MIR.Boot `manifest`: the one reader of format 1

The module is the part of `planning/MANIFEST.md` that sections 0 and 10 give to MIR.Boot. It is written to that specification at notes e10548e: 1.5 as the Coordinator ruled R17's readings, section 4a, and 3.14's ruled readings. It is written on STXlib under FOUNDATION.md's rules. Nothing in it reads a file: every entry is a pure function of bytes. Layer 3 (3.15) is the engine's and is not here. Nothing here has been compiled.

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
| `src/manifest_canonical.cpp` | The identities of 2.6; the canonical-JSON parser of 2.7; the lock of section 4 (reading steps 1 to 5 and the writer of `seedbuild lock --stxlib`); fragments (6.2); distillates (3.11) |
| `tests/manifest_test.cpp` | Runs the corpus through the module |
| `tests/manifest/` | The conformance corpus. Its format is in `tests/manifest/README`. `cases.txt` lists every case, and `syntax-cases.txt` lists the syntax cases shared with STXlib as R17's tests |
| `tests/manifest/converted/` | Each existing `mir.manifest` (MIR.Core's on `mir/boot`, and the seedbuild fixtures), copied as `<name>.manifest`, with the `mir.toml` section 9 makes of it as `<name>.toml`. No manifest is replaced |
| `tests/manifest/canonical/`, `lock/`, `fragment/` | Canonical-JSON cases for each rule of 2.3 and step of 2.7, lock cases for each reading step, and fragment cases. Each is `<stem>.json` (or, for a lock whose input carries digests, `<stem>.template.json`) with `<stem>.expect`, listed in the directory's `cases.txt`. A fragment's class word is `fragment-invalid:<inner class>` |
| `tests/manifest/identities.txt`, `identities.sh` | The identities to admit: each valid manifest case's manifest and target identities, and the policy identity, written `-` until `identities.sh` computes them with b3sum on the build host. The script also fills each lock template's 64-byte placeholders (`declared` for row 0's implicit declaration, and the seal) |
| `policy.toml` | The policy table of 4a: seedbuild.cpp's rows as of eaaf2bd. Its canonical form is the case `policy-ok-table` |

**Bounded work.** P0 runs over the schema's rule graph. `check_table` and `check_value` call each other along that graph, which is acyclic, so the deepest chain is six frames whatever the input. The current keypath is an `InlineVector` of 12 segments. P1, normalization, the plain-tree writer (an explicit stack of 10 frames) and the model use `HashTextIndex`, `OrderedTextIndex`, `Vector` and `InlineVector`, all on STXlib's allocator. No function recurses over data.

## The interfaces of the requests

Each request is used in exactly one function of `src/manifest_requests.cpp`, written against the request's branch in MIR's clone of STXlib (none is on `mir/requests` yet):

- **R17 (S1), the surface reader**, from `mir/json-toml` ca2c36e5 (`stxlib/json_toml.hpp`). The call is `read_json_toml(bytes, JsonTomlLimits, JsonTomlVersion::line("format", {1}))`, which gives a `JsonTomlReadResult` (`document() &`, `failure() const&`, `JsonTomlFailure {error, position}`). `JsonTomlError` holds 10.2's enumerators, with `expected_bracket`.
- **J2, positions**, from the same branch. The functions are `Optional<JsonPosition> JsonDocument::position(JsonRef)` and `name_position(JsonRef)`, and the canonical parser reads with `JsonOptions::positions = true`. Only `byte_offset` is used: line and byte column are the module's (FOUNDATION.md ruling 25).
- **R16 (M1), the member-set check**, from `mir/json-members` bd3685d4. The call is `json_classify_members(document, object, View<JsonMemberRule>, MutableView<u32> member_rules, MutableView<u32> absent)`, which gives `JsonMemberClasses` (`counts()`, `{members, unknown, absent}`), with `json_member_unknown`. The rules are in strictly increasing byte order, as every key table here is.
- **R18 (W1), canonical writing**, from `mir/json-canonical` b5de015b. The writer is `JsonWriter(output, byte_limit, JsonWriterMode::canonical)`, and `copy` honours the mode.
- **BLAKE3**, FOUNDATION.md's request "new", from `mir/blake3` f387e5d7. The call is `stxlib::hash::blake3(View<Byte>)`, which gives `hash::Digest` (32 bytes), through `blake3_identity`.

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
- **Step inputs** (ruled, 3.14): within one step, literal paths, trees and `{ generated, output }` entries are each compared with every earlier one. An exact repeat, or a tree equal to or nested in another, is `duplicate-path`; a pair equal only under ASCII case folding is `path-case-collision`. Each is reported at the later, at the step's place in P1 step 4's walk, and nothing is compared across steps.
- **`unowned-output`** covers a `mir-program` step whose owner is not a library. It is reported at the step's header.
- **Generated entries:** a `generated`, `fragment` or `output` naming a later step is `declared-later`, and one naming no step is `unknown-step`, both at that member's value.
- **`unknown-dependency`** is layer 3's (ruled, 3.1). Of a qualifier, the reader checks only `qualified-own-package`.
- **`canonical-too-large`** cannot be reached by any manifest of at most 1 MiB under the schema counts, so it has no case.
- **The line syntax** has no literals for `generate`, the same as seedbuild v2's parser. Section 9 writes none, and an `@epochs` step cannot be converted from it.

## Identities, the canonical parser and the lock

- **Identities (2.6).**
  - The manifest identity is BLAKE3-256 of the canonical bytes. Each target identity is the same over one element of `target`, as `JsonWriter::copy` writes it in canonical mode.
  - The policy identity is the same over policy.toml's canonical bytes.
  - `declared` for MIR's programs is the same over `[{"stxlib":{"branch":<row 0 branch>,"features":{},"git":<row 0 url, normalized>,"package":"stxlib"}}]`: one `dependencies` object, as though one manifest declared it (ruled). `declared` for packages is the same over the array of each manifest's canonical `dependencies` object, root first.
  - The seal is the same over the canonical bytes of the `lock` value.
  - The model epoch is not here: it digests files (mir/boot/MANIFEST.md 3.7) and is seedbuild's.
- **The canonical parser (2.7)** is STXlib's JSON reader under 2.7's limits and options, with positions. It is followed by the value model over an `InlineVector` of 9 frames, and then the form: the bytes written again by `copy` in canonical mode must equal the input. A failure is `not-canonical` at its byte offset, rendered `<name>:1:<offset + 1>`, with no keypath.
- **The lock (section 4).** `read_lock` runs reading steps 1 to 4:
  1. `not-canonical`.
  2. The schema, `lock-invalid` at the offending value or name, with its keypath:
     - exactly `lock` and `seal`, then `declared`, `format` and `repositories`, then each entry's `manifests`, `requested`, `rev` and `url`, then one of `branch`, `rev` and `tag`;
     - the forms of the table;
     - `url` sorted and distinct, more than 1,024 being `lock-limit`;
     - at the root of stx_build, one entry whose `url` is row 0's.
  3. The seal (`lock-seal`, at `seal`).
  4. `declared` against the expectation (`lock-stale`, at `lock.declared`), then the repositories against those reached (`lock-stale`, at `lock.repositories`; at the root of stx_build, step 2 has already held them to row 0).
  
  `check_fetched` is step 5:
  - a fetched tree at another revision, or whose package manifest has another identity, is `lock-mismatch`, at the entry's `rev` or its `manifests` value;
  - an entry or package the lock does not hold is `lock-stale`.
- **The writer of `seedbuild lock --stxlib <revision>`**, `write_stxlib_lock`, is a pure function of row 0, the revision, STXlib's package name and its manifest's identity. It gives the lock's canonical bytes. Refusing a revision not reachable from row 0's branch (`revision-unreachable`), and the mirror and the file, are seedbuild's.
- **Fragments (6.2).** `read_fragment` is the strict parser, then P0 of the package schema over `data`, `format`, `sources` and `target`, with no `system_headers` or `internal_headers` on a library (`unknown-key`). A failure is `fragment-invalid` with the class found as `inner_class`, rendered `fragment-invalid: <step>/<output>:1:<column>: <class>: <keypath>`.
  - A root member other than the four is `unknown-key` inside (ruled).
  - References, names, splice points and normalization of a fragment are the engine's (layer 3).
- **Distillates (3.11).** `read_distillate` is the strict parser alone: the distillate's schema is open (13, item 9), so `distillate-invalid` is not checked.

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
- **No digest in the corpus has been computed.** `identities.txt` holds `-`, and the lock templates hold placeholders, until `identities.sh` runs with b3sum on the build host. Until then the test notes those cases as not admitted.
- **Reader-dependent positions.** The canonical cases for a byte order mark and for content after the value take their offsets from STXlib's JSON reader. I assumed 0, and the first byte after the value. Every other canonical case's position comes from 2.7's steps 2 and 3.
- **Duplicate names in canonical JSON** have no case, because the offset STXlib's reader reports for a repeated name is its own.
