#!/usr/bin/env bash
# install.sh: install the corpus harness's tools into the yard, on the build host.
#
#   mir/boot/corpus/install.sh
#
# Copies corpus_common.py, record.py and oracle.py from this folder into $MIR_YARD/bin/corpus/
# (default ~/mir) and writes $MIR_YARD/bin/oracle, which runs the installed oracle.py under
# /usr/bin/python3 -I. Builds name the installed record.py as their compiler, linker and
# archiver launcher, and tests reach the oracle as $MIR_ORACLE, which is $MIR_YARD/bin/oracle.
# Each file is written under a temporary name and renamed, so that a build or a test running
# meanwhile sees the old file or the new one, never a partial one. Idempotent. Exit status 0, or
# 1 naming the first failure.
set -euo pipefail

readonly yard="${MIR_YARD:-$HOME/mir}"
readonly here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly target="$yard/bin/corpus"
readonly python=/usr/bin/python3
readonly zstd=/usr/bin/zstd

fail() {
	printf 'install.sh: %s\n' "$1" >&2
	exit 1
}

[ -x "$python" ] || fail "no $python"
[ -x "$zstd" ] || fail "no $zstd (the store is zstd-compressed)"
[ -d "$yard/bin" ] || fail "no $yard/bin: install the yard first (mir/boot/yard/install.sh)"
mkdir -p "$target"

place() {
	local source="$1" destination="$2" mode="$3" temporary
	temporary="$(mktemp "$destination.XXXXXX")"
	cp "$source" "$temporary"
	chmod "$mode" "$temporary"
	mv -f "$temporary" "$destination"
}

for file in corpus_common.py record.py oracle.py; do
	[ -f "$here/$file" ] || fail "no $here/$file"
	place "$here/$file" "$target/$file" 0444
done

launcher="$(mktemp "$yard/bin/oracle.XXXXXX")"
printf '#!/bin/sh\nexec %s -I %s "$@"\n' "$python" "$target/oracle.py" > "$launcher"
chmod 0755 "$launcher"
mv -f "$launcher" "$yard/bin/oracle"

printf 'installed %s/{corpus_common,record,oracle}.py and %s/bin/oracle\n' "$target" "$yard"
printf 'MIR_ORACLE=%s/bin/oracle\n' "$yard"
