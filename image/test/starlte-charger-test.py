#!/usr/bin/python3 -I
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 pulpoff <pashkovsky@gmail.com>
#
# starlte-charger-test.py [OUTDIR]: the Galaxy S9's charging screen on the desk. image/starlte/starlte-charger runs
# against a mock phone (virtual time, scripted power supplies and Power presses, a framebuffer in memory, systemd's
# poweroff and reboot recorded), and the generator against a mock root. OUTDIR (default: none) gets the pictures as
# PNG, to look at.
import importlib.machinery, importlib.util, os, struct, subprocess, sys, tempfile, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "starlte", "starlte-charger")
GEN = os.path.join(HERE, "..", "starlte", "starlte-charger-generator")
OUT = sys.argv[1] if len(sys.argv) > 1 else None

loader = importlib.machinery.SourceFileLoader("starlte_charger", TOOL)
spec = importlib.util.spec_from_loader("starlte_charger", loader)
sc = importlib.util.module_from_spec(spec)
loader.exec_module(sc)

FMT = {"w": 1440, "h": 2960, "bpp": 32, "stride": 1440 * 4, "r": 16, "g": 8, "b": 0, "t": 24, "tlen": 0}
fails = 0


def check(cond, what):
	global fails
	print(("ok   " if cond else "FAIL ") + what)
	fails += 0 if cond else 1


def png(path, frame, fmt):
	w, h, s = fmt["w"], fmt["h"], fmt["stride"]
	raw = bytearray()
	for y in range(0, h, 2):		# half size
		raw.append(0)
		row = frame[y * s:(y + 1) * s]
		for x in range(0, w, 2):
			b, g, r = row[x * 4], row[x * 4 + 1], row[x * 4 + 2]
			raw += bytes((r, g, b))

	def chunk(t, d):
		return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
	with open(path, "wb") as f:
		f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w // 2, h // 2, 8, 2, 0, 0, 0)) +
			chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b""))


class Mock:
	def __init__(self, supplies, keys=(), fb=True, power_key=True):
		self.t = 0.0
		self.sup = supplies		# t -> list of supply dicts
		self.keys = sorted(keys)	# (t, value)
		self.fb, self.power_key = fb, power_key
		self.blanked = None		# None: the panel as S-Boot left it
		self.frames, self.blanks, self.acts, self.states = [], [], [], []

	def now(self):
		return self.t

	def supplies(self):
		return self.sup(self.t)

	def take_display(self):
		if not self.fb:
			raise OSError(2, "No such file or directory: /dev/fb0")
		return dict(FMT)

	def show(self, frame):
		self.frames.append((self.t, frame))

	def blank(self, off):
		self.blanked = off
		self.blanks.append((self.t, off))

	def screen_state(self):
		# the phone's: the connector's DPMS follows the blank (drm_client_modeset_dpms), and the OLED's
		# "backlight" keeps the level asked for (no get_brightness; s9p sends it only with the pipe up)
		s = "dpms: card0-DSI-1 %s; backlight actual/bl_power: panel 379/0" % ("Off" if self.blanked else "On")
		self.states.append(s)
		return s

	def open_keys(self):
		return 1 if self.power_key else 0

	def wait_keys(self, timeout):
		end = self.t + max(0.0, timeout)
		if self.power_key and self.keys and self.keys[0][0] <= end:
			t = self.keys[0][0]
			out = []
			while self.keys and self.keys[0][0] == t:
				out.append(self.keys.pop(0))
			self.t = max(self.t, t)
			return out
		self.t = end
		return []

	def act(self, what):
		self.acts.append((self.t, what))


def supply(online=True, cap=57, status="Charging", health="Good", bhealth="Good"):
	return [{"name": "max77705-charger", "type": "USB", "online": "1" if online else "0", "capacity": None,
		 "status": status if online else "Discharging", "health": health},
		{"name": "max77705-wireless", "type": "Wireless", "online": "0", "capacity": None, "status": None,
		 "health": None},
		{"name": "max17042", "type": "Battery", "online": None, "capacity": str(cap),
		 "status": status if online else "Discharging", "health": bhealth}]


def lit(m, t):
	"""Was the panel on (unblanked) at time t?"""
	state = None
	for bt, off in m.blanks:
		if bt <= t:
			state = not off
	return state


def first_act(m):
	return m.acts[0] if m.acts else (None, None)


print("-- start, the level 5 s, off, unplug at 20 s")
m = Mock(lambda t: supply(online=t < 20))
what = sc.run(m)
check(what == "poweroff" and len(m.acts) == 1, "unplugged: power-off (%s)" % m.acts)
t, _ = first_act(m)
check(21.0 <= t <= 22.0, "power-off 1-2 s after the unplug (%.1f s)" % t)
check(m.blanks[0] == (0.0, False), "the panel on at the start")
check(lit(m, 4.9) is True and lit(m, 5.0) is False, "the level for 5 s, then the panel off (%s)" % m.blanks)
check(m.states and "Off" in m.states[0], "screen off logged with DPMS Off (%s)" % m.states[:1])
check(len(m.frames) >= 1 and len(m.frames[0][1]) == FMT["stride"] * FMT["h"], "a whole frame drawn")
if OUT:
	png(os.path.join(OUT, "charger-57-charging.png"), m.frames[0][1], FMT)

print("-- a charger blip (offline at one poll only) does not power off")
m = Mock(lambda t: supply(online=not (10 <= t < 10.5) and t < 40))
sc.run(m)
t, what = first_act(m)
check(what == "poweroff" and t >= 41, "only the real unplug at 40 s powers off (%s at %.1f)" % (what, t))

print("-- Power: a short press shows the level again, a 1 s hold restarts")
m = Mock(lambda t: supply(), keys=[(10.0, 1), (10.2, 0), (30.0, 1)])
what = sc.run(m)
check(what == "reboot", "held: restart (%s)" % m.acts)
t, _ = first_act(m)
check(abs(t - 31.0) < 0.01, "restart 1 s into the hold (%.2f s)" % t)
check(lit(m, 10.2) is True and lit(m, 15.1) is True and lit(m, 15.3) is False,
      "the short press at 10.0-10.2 s: on until 15.2 s (%s)" % m.blanks)
check(lit(m, 30.5) is False, "a hold does not light the panel first")
check(not any(a == "poweroff" for _, a in m.acts), "no power-off")

print("-- a press during the 5 s extends it")
m = Mock(lambda t: supply(online=t < 30), keys=[(3.0, 1), (3.1, 0)])
sc.run(m)
check(lit(m, 7.9) is True and lit(m, 8.2) is False, "on until 8.1 s (%s)" % m.blanks)
check(sum(1 for _, off in m.blanks if not off) == 1, "unblanked once only")

print("-- the battery under 1 % for 10 min")
m = Mock(lambda t: supply(cap=0, status="Charging"))
sc.run(m)
t, what = first_act(m)
check(what == "poweroff" and 600 <= t <= 601.5, "power-off after 10 min at 0 %% (%s at %.1f)" % (what, t))
if OUT:
	png(os.path.join(OUT, "charger-0.png"), m.frames[0][1], FMT)

print("-- 1 % is not under 1 %")
m = Mock(lambda t: supply(cap=1, online=t < 900))
sc.run(m)
t, what = first_act(m)
check(what == "poweroff" and t >= 900, "only the unplug at 900 s (%s at %.1f)" % (what, t))

print("-- a charger fault for 30 s")
m = Mock(lambda t: supply(health="Overvoltage" if t >= 5 else "Good"))
sc.run(m)
t, what = first_act(m)
check(what == "poweroff" and 35 <= t <= 36.5, "power-off 30 s into the fault (%s at %.1f)" % (what, t))

print("-- a fault that clears within 30 s, and a battery fault")
m = Mock(lambda t: supply(health="Overvoltage" if 5 <= t < 20 else "Good", bhealth="Overheat" if t >= 50 else "Good"))
sc.run(m)
t, what = first_act(m)
check(what == "poweroff" and 80 <= t <= 81.5, "only the battery's lasting fault from 50 s (%s at %.1f)" % (what, t))

print("-- full: no charge mark; low: red")
m = Mock(lambda t: supply(cap=100, status="Full", online=t < 3))
sc.run(m)
check(len(m.frames) >= 1, "drawn")
if OUT:
	png(os.path.join(OUT, "charger-100-full.png"), m.frames[0][1], FMT)
m = Mock(lambda t: supply(cap=3, online=t < 3))
sc.run(m)
if OUT:
	png(os.path.join(OUT, "charger-3.png"), m.frames[0][1], FMT)

print("-- no framebuffer, no power key")
m = Mock(lambda t: supply(online=t < 10), fb=False, power_key=False)
what = sc.run(m)
check(what == "poweroff" and not m.blanks and not m.frames, "still powers off on the unplug, draws nothing")

print("-- no charger at the start (unplugged between the generator and the service)")
m = Mock(lambda t: supply(online=False))
sc.run(m)
t, what = first_act(m)
check(what == "poweroff" and t <= 1.5, "power-off at once (%s at %.1f)" % (what, t))

print("-- the picture: colours where expected")
f = sc.picture(FMT, 57, True)
def pix(x, y):
	o = y * FMT["stride"] + x * 4
	return (f[o + 2], f[o + 1], f[o])
bw = FMT["w"] * 0.34
bx, by, bh = (FMT["w"] - bw) / 2, FMT["h"] * 0.28, bw * 1.8
check(pix(int(bx + 40), int(by + bh - 60)) == (0x3d, 0xdc, 0x84), "green fill at the bottom")
check(pix(int(bx + 40), int(by + 60)) == (0, 0, 0), "empty at the top")
check(pix(int(bx + 1), int(by + bh / 2)) == (0xff, 0xff, 0xff), "white outline")
check(pix(int(FMT["w"] / 2), int(by + bh / 2)) == (0xff, 0xff, 0xff), "the charge mark in the middle")
check(pix(10, 10) == (0, 0, 0), "black around")

print("-- the generator")
def gen(mark, online, cmdline="console=tty0 starlte.debug", gtype="USB"):
	with tempfile.TemporaryDirectory() as r:
		os.makedirs(r + "/var/lib/starlte")
		os.makedirs(r + "/proc")
		os.makedirs(r + "/dev")
		for name, typ, on in (("max77705-charger", gtype, online), ("max17042", "Battery", None)):
			d = r + "/sys/class/power_supply/" + name
			os.makedirs(d)
			open(d + "/type", "w").write(typ + "\n")
			if on is not None:
				open(d + "/online", "w").write(("1" if on else "0") + "\n")
		if mark:
			open(r + "/var/lib/starlte/powered-off", "w").close()
		open(r + "/proc/cmdline", "w").write(cmdline + "\n")
		open(r + "/dev/kmsg", "w").close()
		for d in ("normal", "early", "late"):
			os.makedirs(r + "/gen/" + d)
		env = dict(os.environ, STARLTE_CHARGER_ROOT=r)
		subprocess.run(["sh", GEN, r + "/gen/normal", r + "/gen/early", r + "/gen/late"], env=env, check=True)
		link = r + "/gen/early/default.target"
		target = os.readlink(link) if os.path.islink(link) else None
		others = os.listdir(r + "/gen/normal") + os.listdir(r + "/gen/late")
		kmsg = open(r + "/dev/kmsg").read().strip()
		mark_left = os.path.exists(r + "/var/lib/starlte/powered-off")
		return target, others, kmsg, mark_left
t, o, k, ml = gen(True, True)
check(t == "/usr/lib/systemd/system/starlte-charger.target" and not o, "mark + charger: the charging screen (%s)" % t)
check("max77705-charger online" in k, "said so in the kernel log (%s)" % k)
check(ml, "the generator only reads: the mark stays for starlte-poweroff-unmark")
t, o, k, ml = gen(False, True)
check(t is None and not k, "no mark: VibeOS, silently")
t, o, k, ml = gen(True, False)
check(t is None and "no charger" in k, "mark, no charger: VibeOS (%s)" % k)
t, o, k, ml = gen(True, True, cmdline="console=tty0 starlte.nocharger quiet")
check(t is None, "starlte.nocharger: VibeOS")
t, o, k, ml = gen(True, True, gtype="Wireless")
check(t is not None, "a wireless charger counts")
r = subprocess.run(["sh", GEN], env=dict(os.environ, STARLTE_CHARGER_ROOT="/nonexistent"))
check(r.returncode == 0, "no arguments (systemd-analyze and the like): nothing, exit 0")

print("%d failures" % fails)
sys.exit(1 if fails else 0)
