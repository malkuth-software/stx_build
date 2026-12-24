#!/usr/bin/env bash
# install.sh: lay out the MIR build yard under $MIR_YARD (default ~/mir) on the
# build host, install the yard's tools into $MIR_YARD/bin and mir.slice as a
# system unit. Idempotent. Run on the build host, as the yard's user with
# non-interactive sudo, from the mirrored tree:
#
#   ~/mir/boot/src/mir/boot/yard/install.sh
#
# It creates corpus/, bin/, run/ and log/; seed/ belongs to the seed module,
# <program>/src/ and <program>/out/ are created by mirror, and main/ by
# mirror --main. It installs /etc/systemd/system/mir.slice, reloads the system
# manager, and removes the earlier user-level mir.slice. It touches no other
# unit and starts nothing.
set -euo pipefail

readonly program_name=install.sh
readonly tools=(slot pause resume mirror run-on)
readonly system_unit=/etc/systemd/system/mir.slice

fail() {
	printf '%s: %s\n' "$program_name" "$1" >&2
	exit 1
}

yard="${MIR_YARD:-$HOME/mir}"
source_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
user_unit="$HOME/.config/systemd/user/mir.slice"
uid="$(id -u)"

# Everything that can be refused is refused before anything is written.
case "$yard" in
/*) ;;
*) fail "MIR_YARD is '$yard', not an absolute path; nothing installed" ;;
esac
[ "$uid" -ne 0 ] || fail "run as the yard's user, not as root; nothing installed"
for name in "${tools[@]}" mir.slice; do
	[ -f "$source_dir/$name" ] || fail "$source_dir/$name is missing; nothing installed"
done
sudo -n true 2>/dev/null || fail "sudo needs a password; install.sh needs non-interactive sudo; nothing installed"

# The earlier user-level slice is removed only when no task is left in it.
if [ -e "$user_unit" ]; then
	export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$uid}"
	tasks="$(systemctl --user show -P TasksCurrent mir.slice 2>/dev/null || true)"
	case "$tasks" in
	'' | 0 | '[not set]') ;;
	*) fail "the user-level mir.slice still holds $tasks tasks; let its jobs end, then run install.sh again; nothing installed" ;;
	esac
fi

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

sudo -n install -m 0644 -o root -g root -- "$source_dir/mir.slice" "$system_unit.new" ||
	fail "could not copy mir.slice to $system_unit.new; the tools are installed, mir.slice is unchanged"
sudo -n mv -f -- "$system_unit.new" "$system_unit" ||
	fail "could not rename $system_unit.new over $system_unit; both are left"
sudo -n systemctl daemon-reload ||
	fail "sudo systemctl daemon-reload failed; $system_unit is written but not loaded"
load_state="$(systemctl show -P LoadState mir.slice)" ||
	fail "systemctl show mir.slice failed; $system_unit is written, its load state is unknown"
[ "$load_state" = loaded ] ||
	fail "mir.slice is '$load_state' after daemon-reload, not loaded; $system_unit is written"

if [ -e "$user_unit" ]; then
	systemctl --user stop mir.slice 2>/dev/null || true
	rm -f -- "$user_unit" || fail "could not remove $user_unit; the system slice is installed"
	systemctl --user daemon-reload ||
		fail "systemctl --user daemon-reload failed after removing $user_unit; the system slice is installed"
fi

printf 'yard installed at %s; mir.slice is %s\n' "$yard" "$system_unit"
