#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 pulpoff <40654959+pulpoff@users.noreply.github.com>
#
# s10e-bt-addr-test.sh [SCRIPT]: on the desk, s10e/s10e-bt-addr against a stand-in for the kernel's controller, which
# behaves as hci_core.c and mgmt.c do:
#   - late: bluetoothd has not come yet. The controller is up for its two seconds after the setup without being "on":
#     "power off" does nothing, and an address given to it while it is up takes it off the list for good
#   - early: bluetoothd has it on: "power off" takes it down
#   - none: no controller appears; the script ends with 0 and gives no address (its wait shortened here)
# Each time the controller must end up listed, on, and with the EFS's address. Exit 0 when all passed.
set -u
H=$(cd "$(dirname "$0")/.." && pwd)
S=${1:-$H/s10e/s10e-bt-addr}
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fails=$((fails + 1)); fi; }
mkdir "$T/bin"
cat > "$T/bin/btmgmt" <<'E'
#!/bin/sh
# up: the controller is open; on: mgmt shows it "powered"; listed: mgmt has it in its list
get() { cat "$STATE/$1"; }
shift 2
case $1 in
info) [ "$(get listed)" = 0 ] || printf 'hci0:\tPrimary controller\n\taddr %s version 10 manufacturer 15 class 0x000000\n' "$(get addr)" ;;
power)
	[ "$(get listed)" = 1 ] || exit 1
	if [ "$2" = on ]; then echo 1 > "$STATE/up"; echo 1 > "$STATE/on"
	elif [ "$(get on)" = 1 ]; then echo 0 > "$STATE/up"; echo 0 > "$STATE/on"; fi ;;
public-addr)
	[ "$(get listed)" = 1 ] && [ "$(get on)" = 0 ] || exit 1
	echo "$2" > "$STATE/addr"
	echo "$2" >> "$STATE/given"
	[ "$(get up)" = 0 ] || echo 0 > "$STATE/listed" ;;
esac
E
printf '#!/bin/sh\n[ "$2" != down ] || { echo 0 > "$STATE/up"; echo 0 > "$STATE/on"; }\n' > "$T/bin/hciconfig"
printf '#!/bin/sh\nprintf "02:00:00:0A:0B:0C\\n"\n' > "$T/bin/debugfs"
printf '#!/bin/sh\n:\n' > "$T/bin/sco"
chmod 755 "$T/bin/"*
sed "s|/usr/local/sbin/s10e-bt-sco|$T/bin/sco|; s|seq 1 60|seq 1 1|" "$S" > "$T/script"
run() {	# NAME LISTED UP ON
	STATE=$T/$1
	export STATE
	mkdir "$STATE"
	echo "$2" > "$STATE/listed"
	echo "$3" > "$STATE/up"
	echo "$4" > "$STATE/on"
	echo 43:75:B1:00:1F:AC > "$STATE/addr"
	PATH="$T/bin:$PATH" sh "$T/script" > /dev/null 2>&1
	rc=$?
}
for c in late:0 early:1; do
	run "${c%:*}" 1 1 "${c#*:}"
	check "${c%:*}: listed and on" '[ "$(cat "$STATE/listed")$(cat "$STATE/up")$(cat "$STATE/on")" = 111 ]'
	check "${c%:*}: the EFS's address" '[ "$(cat "$STATE/addr")" = 02:00:00:0A:0B:0C ] && [ $rc = 0 ]'
done
run none 0 0 0
check "none: exit 0, no address given" '[ $rc = 0 ] && [ ! -e "$STATE/given" ]'
[ $fails = 0 ] && echo "all passed" || echo "$fails failed"
exit $fails
