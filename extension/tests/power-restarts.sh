#!/bin/sh
# power-restarts.sh SOURCE_DIR: the power menu's own restarts (restarts.js), driven by power-restarts.js on files of
# the test's own: what /etc/vibeos/android and /etc/vibeos/recovery give; and, where the source tree has
# image/build-device.sh, what its block writes to /etc/vibeos/recovery for each device (run as it is, into a folder of
# the test's own) and what that gives, on both of the S10e's installs. GLib is real; nothing draws, no bus.
set -eu
src=$(cd "$1" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d)
trap 'rm -rf "${t:?}"' EXIT
cp "$src/restarts.js" "$here/power-restarts.js" "$t/"
mkdir "$t/devices"
B=$src/../image/build-device.sh
if [ -f "$B" ]; then
	# the block from its comment to its install line, run for each device
	sed -n '/^# \/etc\/vibeos\/recovery: /,/^\[ -z "\$R" \]/p' "$B" > "$t/block.sh"
	grep -q '^\[ -z "\$R" \]' "$t/block.sh" || { echo "power-restarts.sh: no /etc/vibeos/recovery block in $B" >&2; exit 1; }
	for d in s10e s20 poco starlte s5e nabu; do
		mkdir "$t/devices/$d"
		(DEV=$d P=$t/devices/$d; log() { :; }; . "$t/block.sh")
	done
fi
gjs -m "$t/power-restarts.js" "$t"
