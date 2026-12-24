#!/usr/bin/env bash
# The independent computation of every identity in the conformance corpus
# (planning/MANIFEST.md 2.6), with b3sum, the upstream BLAKE3 tool. Run on
# the build host, from anywhere; it writes beside itself:
#
#   identities.txt     each line `<stem> <kind> <index> <digest>`; a digest
#                      of `-` is replaced by b3sum's over the exact bytes 2.6
#                      hashes for that identity:
#                        manifest  the case's canonical bytes, <stem>.json
#                        target    the canonical bytes of element <index> of
#                                  its `target`, the substring of <stem>.json
#                        policy    the canonical bytes of policy-ok-table.json
#   lock/<stem>.json   from lock/<stem>.template.json: each 64-byte
#                      placeholder replaced by the digest it stands for:
#                        DECLARED____...      b3sum of the canonical array of
#                                             row 0's implicit declaration as
#                                             one dependencies object,
#                                             [{"stxlib":{...}}], branch
#                                             mir/requests
#                        DECLAREDMAIN____...  the same with branch main
#                        SEAL____...          b3sum of the canonical bytes of
#                                             the `lock` value, after the
#                                             declarations are replaced
#
# Row 0 for the corpus is url https://github.com/malkuth-software/stxlib, branch
# mir/requests (tests/manifest_test.cpp). tests/manifest_test.cpp admits an
# identity case only when the module's digest equals the one written here;
# a `-` is not admitted.

set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
command -v b3sum >/dev/null || { echo "identities.sh: b3sum is not installed" >&2; exit 1; }
command -v python3 >/dev/null || { echo "identities.sh: python3 is not installed" >&2; exit 1; }

python3 -I - "$here" <<'PY'
import json, os, subprocess, sys

here = sys.argv[1]

def b3(data):
    run = subprocess.run(["b3sum", "--no-names"], input=data, stdout=subprocess.PIPE, check=True)
    digest = run.stdout.decode().strip()
    assert len(digest) == 64 and all(c in "0123456789abcdef" for c in digest), digest
    return digest

def value_span(text, start):
    # The [start, end) of the JSON value beginning at text[start], in
    # characters of the decoded text; the bytes are its UTF-8 encoding.
    _, end = json.JSONDecoder().raw_decode(text, start)
    return start, end

def target_bytes(text, index):
    at = text.index('"target":[') + len('"target":[')
    for i in range(index + 1):
        start, end = value_span(text, at)
        if i == index:
            return text[start:end].encode("utf-8")
        at = end + 1  # past the comma

lines = open(os.path.join(here, "identities.txt"), encoding="utf-8").read().splitlines()
written = []
for line in lines:
    stem, kind, index, digest = line.split(" ")
    if digest == "-":
        canonical = open(os.path.join(here, stem + ".json"), "rb").read()
        if kind == "manifest" or kind == "policy":
            digest = b3(canonical)
        elif kind == "target":
            digest = b3(target_bytes(canonical.decode("utf-8"), int(index)))
        else:
            raise SystemExit("identities.sh: unknown identity kind " + kind)
    written.append(" ".join([stem, kind, index, digest]))
open(os.path.join(here, "identities.txt"), "w", encoding="utf-8").write("".join(l + "\n" for l in written))

URL = "https://github.com/malkuth-software/stxlib"
def declaration(branch):
    return ('[{"stxlib":{"branch":"%s","features":{},"git":"%s","package":"stxlib"}}]' % (branch, URL)).encode("utf-8")
DECLARED = "DECLARED" + "_" * 56
DECLARED_MAIN = "DECLAREDMAIN" + "_" * 52
SEAL = "SEAL" + "_" * 60
lock_dir = os.path.join(here, "lock")
for name in sorted(os.listdir(lock_dir)):
    if not name.endswith(".template.json"):
        continue
    text = open(os.path.join(lock_dir, name), encoding="utf-8").read()
    text = text.replace(DECLARED_MAIN, b3(declaration("main")))
    text = text.replace(DECLARED, b3(declaration("mir/requests")))
    if SEAL in text:
        at = text.index('"lock":') + len('"lock":')
        start, end = value_span(text, at)
        text = text.replace(SEAL, b3(text[start:end].encode("utf-8")))
    open(os.path.join(lock_dir, name[: -len(".template.json")] + ".json"), "w", encoding="utf-8").write(text)
print("identities.sh: identities.txt and lock/*.json written")
PY
