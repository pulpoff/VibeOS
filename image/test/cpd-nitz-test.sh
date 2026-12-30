#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 pulpoff <pashkovsky@gmail.com>
#
# cpd-nitz-test.sh [EXYNOS-CPD]: on the desk, exynos-cpd's network time (s10e/exynos-cpd-nitz.diff) against a fake CP:
#   - ModemManager's Time check passes before the network's time came: AT+CTZU=1 is OK, AT+CCLK? an OK with nothing
#     (ModemManager reads no zone from it), AT+CCLK=? OK, and a time set with AT+CCLK= is refused
#   - the S10e's own MISC 0a:05 from Germany's network (kit/modem/private/rild-1and1.decoded.txt, 2026-10-29 19:31:40
#     UTC, +04 quarter-hours, the PLMN 26202): AT+CCLK? is that time in Germany's, +04, as ModemManager parses it
#   - a negative offset (the United States, -5 h: tz -20 as a signed byte): the time and -20
#   - registered on a network of another country than the one that sent the time, or not registered: an OK with
#     nothing, so that ModemManager keeps no zone of the country before
#   - a frame that is no time (month 13, tz_valid 0) changes nothing
#   - the log has the zone and the network's code, never the IMSI or the IMEI
# EXYNOS-CPD: an exynos-cpd with or without it (without, the repository's diff is applied to a copy); without it,
# S10E_STAGE's exynos-cpd with the earlier diffs (private, model, ws46, cusd, cfun, airplane) applied, or a skip
# (exit 77). Prints one line per check and "all passed" or the failures; exit 0 when all passed. Needs python3.
set -u
H=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir -p "$T/root/usr/local/sbin"
CPD=$T/root/usr/local/sbin/exynos-cpd
case ${1:-} in
'')
	[ -n "${S10E_STAGE:-}" ] && [ -f "$S10E_STAGE/usr/local/sbin/exynos-cpd" ] ||
		{ echo "skip: no exynos-cpd (give one, or set S10E_STAGE)"; exit 77; }
	cp "$S10E_STAGE/usr/local/sbin/exynos-cpd" "$CPD"
	for d in private model ws46 cusd cfun airplane; do
		patch -R --dry-run -s -p1 -d "$T/root" < "$H/s10e/exynos-cpd-$d.diff" > /dev/null 2>&1 ||
			patch --no-backup-if-mismatch -s -p1 -d "$T/root" < "$H/s10e/exynos-cpd-$d.diff" || exit 2
	done ;;
*)
	cp "$1" "$CPD" || exit 2 ;;
esac
if ! grep -q 'def nitz_rx' "$CPD"; then
	patch --no-backup-if-mismatch -s -p1 -d "$T/root" < "$H/s10e/exynos-cpd-nitz.diff" ||
		{ echo "FAIL s10e/exynos-cpd-nitz.diff applies"; exit 1; }
fi

python3 -I - "$CPD" "$T" <<'PY'
import calendar, datetime, importlib.machinery, importlib.util, os, re, struct, sys
CPD, T = sys.argv[1], sys.argv[2]
loader = importlib.machinery.SourceFileLoader('cpd', CPD)
spec = importlib.util.spec_from_loader('cpd', loader)
cpd = importlib.util.module_from_spec(spec)
loader.exec_module(cpd)


class CP:
    def __init__(self):
        self.mseq, self.sent = 0, []
    def send(self, group, index, typ, data=b''):
        self.mseq = (self.mseq + 1) & 0xff or 1
        self.sent.append((self.mseq, group, index, typ, bytes(data)))
        return self.mseq


logged = []
cpd.log = lambda *a: logged.append(' '.join(str(x) for x in a))
r, w = os.pipe()
os.set_blocking(r, False)
cp = CP()
at = cpd.Atd(w, cp, T)
at.echo = False
at.cmee = 1
IMSI, IMEI = '262011234567890', '354321098765432'
home = (0x02, 0x07, 0x1234, 0x0012345)
searching = (0x07, 0x07, 0, 0)
at.st.update(sim=0x00, imsi=IMSI, imei=IMEI, cs=home, ps=home, plmn='26202')
fails = 0


def read():
    try:
        return os.read(r, 65536).decode()
    except BlockingIOError:
        return ''


def cmd(line):
    read()
    at.feed(line.encode() + b'\r')
    return read()


def lines(out):
    return [x for x in out.replace('\r', '\n').split('\n') if x]


def check(what, ok, why=''):
    global fails
    print(('ok   %s' % what) if ok else ('FAIL %s: %s' % (what, why)), flush=True)
    fails += not ok


# ModemManager's parse of +CCLK (mm-modem-helpers.c, mm_parse_cclk_response): local time and quarter-hours
CCLK = re.compile(r'\+CCLK:\s*"?(\d+)/(\d+)/(\d+),(\d+):(\d+):(\d+)([-+]\d+)?"?')


def mm(out):
    m = CCLK.search(out)
    if not m:
        return None
    y, mo, d, h, mi, s = (int(x) for x in m.groups()[:6])
    tz = int(m.group(7) or 0)
    local = calendar.timegm((2000 + y, mo, d, h, mi, s, 0, 0, 0))
    return local - tz * 900, tz * 15        # UTC, offset in minutes


check('AT+CTZU=1 (ModemManager\'s check) is OK', lines(cmd('AT+CTZU=1')) == ['OK'])
out = cmd('AT+CCLK?')
check('AT+CCLK? before the network\'s time: OK with nothing', lines(out) == ['OK'], repr(out))
check('AT+CCLK=? is OK', lines(cmd('AT+CCLK=?')) == ['OK'])
out = cmd('AT+CCLK="26/10/29,20:31:40+04"')
check('AT+CCLK= is refused', lines(out) == ['+CME ERROR: 3'], repr(out))

# the S10e's own frame, on Germany's network
at.ipc_rx(0x0a, 0x05, 3, 0, bytes.fromhex('02011a0a1d131f2804000401323632303223'))
out = cmd('AT+CCLK?')
got = mm(out)
want = calendar.timegm((2026, 10, 29, 19, 31, 40, 0, 0, 0))
check('Germany\'s 0a:05: AT+CCLK? is 26/10/29 20:31:40 at +04', got is not None and got[1] == 60 and
      0 <= got[0] - want <= 2 and '"26/10/29,20:31:4' in out and lines(out)[-1] == 'OK', repr(out))

# the United States, -5 h
at.st.update(plmn='310260')
utc = datetime.datetime(2026, 12, 30, 15, 0, 0)
frame = bytes([0x02, 0x01, utc.year - 2000, utc.month, utc.day, utc.hour, utc.minute, utc.second]) + \
    struct.pack('b', -20) + bytes([0x00, 0x04, 0x01]) + b'310260'
at.ipc_rx(0x0a, 0x05, 3, 0, frame)
out = cmd('AT+CCLK?')
got = mm(out)
check('the United States at -5 h: AT+CCLK? is 10:00 at -20', got is not None and got[1] == -300 and
      '"26/12/30,10:00:0' in out and out.count('-20"') == 1, repr(out))

# another country's network than the time's, then no registration
at.st.update(plmn='42501')
out = cmd('AT+CCLK?')
check('on Israel\'s network with the United States\' time: OK with nothing', lines(out) == ['OK'], repr(out))
at.st.update(plmn='310410')
check('on another network of the same country: its time', mm(cmd('AT+CCLK?')) is not None)
at.reg_update('cs', searching)
at.reg_update('ps', searching)
out = cmd('AT+CCLK?')
check('not registered: OK with nothing', lines(out) == ['OK'], repr(out))
at.reg_update('cs', home)
at.reg_update('ps', home)

# frames that are no time
before = at.nitz
at.ipc_rx(0x0a, 0x05, 3, 0, bytes([0x02, 0x01, 26, 13, 1, 0, 0, 0, 4, 0, 4]) + b'26202#')
at.ipc_rx(0x0a, 0x05, 3, 0, bytes([0x00, 0x00, 26, 12, 1, 0, 0, 0, 4, 0, 4]) + b'26202#')
check('month 13 or tz_valid 0 changes nothing', at.nitz == before)

text = '\n'.join(logged)
check('the log has the zone and the network', 'UTC+01:00' in text and '26202' in text and 'UTC-05:00' in text,
      text)
check('the log has no IMSI or IMEI', IMSI not in text and IMEI not in text and IMSI[:10] not in text, text)
print('all passed' if not fails else '%d failed' % fails)
sys.exit(1 if fails else 0)
PY
