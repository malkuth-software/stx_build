#!/usr/bin/env bash
# install.sh: lay out the MIR build yard under $MIR_YARD (default ~/mir) on the
# build host, install the yard's tools into $MIR_YARD/bin and mir.slice as a
# systemd user unit. Idempotent. Run on the build host from the mirrored tree:
#
#   ~/mir/boot/src/mir/boot/yard/install.sh
#
# It creates corpus/, bin/, run/ and log/; seed/ belongs to the seed module and
# <program>/src/ and <program>/out/ are created by mirror. It touches no unit
# other than mir.slice and starts nothing.
set -euo pipefail

readonly program_name=install.sh
readonly tools=(slot pause resume mirror run-on)

fail() {
	printf '%s: %s\n' "$program_name" "$1" >&2
	exit 1
}

yard="${MIR_YARD:-$HOME/mir}"
source_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
unit_dir="$HOME/.config/systemd/user"
uid="$(id -u)"
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$uid}"

# Everything that can be refused is refused before anything is written.
case "$yard" in
/*) ;;
*) fail "MIR_YARD is '$yard', not an absolute path; nothing installed" ;;
esac
for name in "${tools[@]}" mir.slice; do
	[ -f "$source_dir/$name" ] || fail "$source_dir/$name is missing; nothing installed"
done
[ -S "$XDG_RUNTIME_DIR/bus" ] ||
	fail "no user bus at $XDG_RUNTIME_DIR/bus (user $uid has no running systemd user manager); nothing installed"

for directory in "$yard" "$yard/corpus" "$yard/bin" "$yard/run" "$yard/log"; do
	mkdir -p -- "$directory" || fail "could not create $directory; the layout under $yard is partial"
done

# Each tool is written beside its destination and renamed over it, so that a
# running tool keeps reading its own inode (bash reads a script as it runs).
for name in "${tools[@]}"; do
	install -m 0755 -- "$source_dir/$name" "$yard/bin/.$name.new" ||
		fail "could not copy $name into $yard/bin; the earlier $name, if any, is unchanged"
	mv -f -- "$yard/bin/.$name.new" "$yard/bin/$name" ||
		fail "could not rename $yard/bin/.$name.new over $yard/bin/$name; both are left"
done

mkdir -p -- "$unit_dir" || fail "could not create $unit_dir; the tools are installed, mir.slice is not"
install -m 0644 -- "$source_dir/mir.slice" "$unit_dir/.mir.slice.new" ||
	fail "could not copy mir.slice into $unit_dir; the tools are installed, mir.slice is unchanged"
mv -f -- "$unit_dir/.mir.slice.new" "$unit_dir/mir.slice" ||
	fail "could not rename $unit_dir/.mir.slice.new over $unit_dir/mir.slice; both are left"
systemctl --user daemon-reload ||
	fail "systemctl --user daemon-reload failed; $unit_dir/mir.slice is written but not loaded"
load_state="$(systemctl --user show -P LoadState mir.slice)" ||
	fail "systemctl --user show mir.slice failed; $unit_dir/mir.slice is written, its load state is unknown"
[ "$load_state" = loaded ] ||
	fail "mir.slice is '$load_state' after daemon-reload, not loaded; $unit_dir/mir.slice is written"

# Without linger the user manager, and mir.slice with it, ends with the last
# session; enabling it is the integrator's step, since it needs sudo.
linger="$(loginctl show-user "$uid" -P Linger 2>/dev/null || true)"
if [ "$linger" != yes ]; then
	printf '%s: linger is off for user %s: the user manager and mir.slice end with the last session (sudo loginctl enable-linger %s)\n' \
		"$program_name" "$uid" "$(id -un)" >&2
fi

printf 'yard installed at %s\n' "$yard"
