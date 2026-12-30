#!/usr/bin/python3 -I
# service.py DAEMON SRCDIR: vibeos-timezone against stand-ins of ModemManager, timedated and the notification server,
# all on the bus of the test's own (service.sh runs it in dbus-run-session; the daemon takes that bus for the system
# bus too). Each case starts the daemon afresh with its own settings (the keyfile backend) and the zone it starts in:
#   - MCC 425 (Israel), no network offset: Asia/Jerusalem, a notification, network-zone remembered; a tap on the
#     notification opens Settings' Date and time;
#   - MCC 262 (Germany): Europe/Berlin;
#   - MCC 310 (the United States) with New York's offset now: America/New_York; at Chicago's offset an hour later
#     (the check again, in a country of several offsets), America/Chicago;
#   - the United States with no offset: no change (its zones differ);
#   - no modem, and no ModemManager at all: no change;
#   - a modem not registered: no change;
#   - the switch off: no change; turned on: Asia/Jerusalem;
#   - Germany, then out of coverage, then roaming to the United States while ModemManager still has Germany's
#     offset: the modem's own new one (GetNetworkTime), not Germany's;
#   - the registration lost: the zone stays.
import datetime
import os
import shutil
import subprocess
import sys
import tempfile
import time
import zoneinfo

from gi.repository import Gio, GLib

MM = 'org.freedesktop.ModemManager1'
MM_PATH = '/org/freedesktop/ModemManager1'
MODEM = MM_PATH + '/Modem/0'
TD = 'org.freedesktop.timedate1'
NOTIFY = 'org.freedesktop.Notifications'

XML = '''<node>
  <interface name="org.freedesktop.DBus.ObjectManager">
    <method name="GetManagedObjects"><arg type="a{oa{sa{sv}}}" direction="out"/></method>
    <signal name="InterfacesAdded"><arg type="o"/><arg type="a{sa{sv}}"/></signal>
    <signal name="InterfacesRemoved"><arg type="o"/><arg type="as"/></signal>
  </interface>
  <interface name="org.freedesktop.ModemManager1.Modem">
    <property name="State" type="i" access="read"/>
    <property name="SignalQuality" type="(ub)" access="read"/>
  </interface>
  <interface name="org.freedesktop.ModemManager1.Modem.Modem3gpp">
    <property name="RegistrationState" type="u" access="read"/>
    <property name="OperatorCode" type="s" access="read"/>
  </interface>
  <interface name="org.freedesktop.ModemManager1.Modem.Time">
    <method name="GetNetworkTime"><arg type="s" direction="out"/></method>
    <property name="NetworkTimezone" type="a{sv}" access="read"/>
  </interface>
  <interface name="org.freedesktop.timedate1">
    <method name="SetTimezone"><arg type="s" direction="in"/><arg type="b" direction="in"/></method>
    <property name="Timezone" type="s" access="read"/>
  </interface>
  <interface name="org.freedesktop.Application">
    <method name="ActivateAction">
      <arg type="s" direction="in"/><arg type="av" direction="in"/><arg type="a{sv}" direction="in"/>
    </method>
  </interface>
  <interface name="org.freedesktop.Notifications">
    <signal name="ActionInvoked"><arg type="u"/><arg type="s"/></signal>
    <method name="Notify">
      <arg type="s" direction="in"/><arg type="u" direction="in"/><arg type="s" direction="in"/>
      <arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="as" direction="in"/>
      <arg type="a{sv}" direction="in"/><arg type="i" direction="in"/><arg type="u" direction="out"/>
    </method>
  </interface>
</node>'''

SCHEMA = '''<?xml version="1.0" encoding="UTF-8"?>
<schemalist>
  <schema id="org.gnome.desktop.datetime" path="/org/gnome/desktop/datetime/">
    <key name="automatic-timezone" type="b"><default>false</default></key>
  </schema>
</schemalist>'''


class Standin:
    def __init__(self, bus):
        self.bus = bus
        self.node = Gio.DBusNodeInfo.new_for_xml(XML)
        self.zone = 'UTC'
        self.sets = []
        self.notes = []
        self.opened = []
        self.modem = None           # {'reg': u, 'code': s, 'tz': {offset, dst-offset} or None, 'time': iso or None}
        self.mm_ids = []
        self.mm_owner = 0
        self.bus.register_object(MM_PATH, self.iface('org.freedesktop.DBus.ObjectManager'), self.call, None, None)
        self.bus.register_object('/org/freedesktop/timedate1', self.iface(TD), self.call, self.get, None)
        self.bus.register_object('/org/freedesktop/Notifications', self.iface(NOTIFY), self.call, None, None)
        self.bus.register_object('/vibeos/Settings', self.iface('org.freedesktop.Application'), self.call, None, None)
        for name in (TD, NOTIFY, 'vibeos.Settings'):
            Gio.bus_own_name_on_connection(bus, name, Gio.BusNameOwnerFlags.NONE, None, None)

    def iface(self, name):
        return self.node.lookup_interface(name)

    def mm_start(self):
        self.mm_owner = Gio.bus_own_name_on_connection(self.bus, MM, Gio.BusNameOwnerFlags.NONE, None, None)
        wait(lambda: owner(self.bus, MM))

    def mm_stop(self):
        if self.mm_owner:
            Gio.bus_unown_name(self.mm_owner)
            self.mm_owner = 0
            wait(lambda: not owner(self.bus, MM))

    def modem_props(self):
        m = self.modem
        out = {
            MM + '.Modem': {'State': GLib.Variant('i', 11), 'SignalQuality': GLib.Variant('(ub)', (70, True))},
            MM + '.Modem.Modem3gpp': {'RegistrationState': GLib.Variant('u', m['reg']),
                                      'OperatorCode': GLib.Variant('s', m['code'])},
            MM + '.Modem.Time': {'NetworkTimezone': GLib.Variant('a{sv}', tzdict(m['tz']))},
        }
        return out

    def add_modem(self, reg, code, tz=None, time=None):
        self.modem = {'reg': reg, 'code': code, 'tz': tz, 'time': time}
        for i in ('Modem', 'Modem.Modem3gpp', 'Modem.Time'):
            self.mm_ids.append(self.bus.register_object(MODEM, self.iface(MM + '.' + i), self.call, self.get, None))
        self.bus.emit_signal(None, MM_PATH, 'org.freedesktop.DBus.ObjectManager', 'InterfacesAdded',
                             GLib.Variant('(oa{sa{sv}})', (MODEM, self.modem_props())))

    def remove_modem(self):
        for i in self.mm_ids:
            self.bus.unregister_object(i)
        self.mm_ids = []
        self.bus.emit_signal(None, MM_PATH, 'org.freedesktop.DBus.ObjectManager', 'InterfacesRemoved',
                             GLib.Variant('(oas)', (MODEM, [MM + '.Modem', MM + '.Modem.Modem3gpp',
                                                            MM + '.Modem.Time'])))
        self.modem = None

    def change(self, iface, **props):
        """the modem's properties change, as ModemManager sends it"""
        changed = {}
        for k, v in props.items():
            if k == 'reg':
                self.modem['reg'] = v
                changed['RegistrationState'] = GLib.Variant('u', v)
            elif k == 'code':
                self.modem['code'] = v
                changed['OperatorCode'] = GLib.Variant('s', v)
            elif k == 'tz':
                self.modem['tz'] = v
                changed['NetworkTimezone'] = GLib.Variant('a{sv}', tzdict(v))
            elif k == 'time':
                self.modem['time'] = v
                continue
            elif k == 'signal':
                changed['SignalQuality'] = GLib.Variant('(ub)', (v, True))
        if changed:
            self.bus.emit_signal(None, MODEM, 'org.freedesktop.DBus.Properties', 'PropertiesChanged',
                                 GLib.Variant('(sa{sv}as)', (MM + '.' + iface, changed, [])))

    def call(self, bus, sender, path, iface, method, params, inv):
        if method == 'GetManagedObjects':
            objs = {MODEM: self.modem_props()} if self.modem else {}
            inv.return_value(GLib.Variant('(a{oa{sa{sv}}})', (objs,)))
        elif method == 'GetNetworkTime':
            if self.modem and self.modem['time']:
                inv.return_value(GLib.Variant('(s)', (self.modem['time'],)))
            else:
                inv.return_dbus_error(MM + '.Error.Core.Failed', 'Network time unavailable')
        elif method == 'SetTimezone':
            zone, interactive = params.unpack()
            self.sets.append((zone, interactive))
            self.zone = zone
            bus.emit_signal(None, '/org/freedesktop/timedate1', 'org.freedesktop.DBus.Properties', 'PropertiesChanged',
                            GLib.Variant('(sa{sv}as)', (TD, {'Timezone': GLib.Variant('s', zone)}, [])))
            inv.return_value(None)
        elif method == 'ActivateAction':
            self.opened.append(params.unpack()[:2])
            inv.return_value(None)
        elif method == 'Notify':
            p = params.unpack()
            self.notes.append((p[3], p[4], p[6].get('desktop-entry')))
            inv.return_value(GLib.Variant('(u)', (len(self.notes),)))

    def get(self, bus, sender, path, iface, prop):
        if iface == TD:
            return GLib.Variant('s', self.zone)
        return self.modem_props()[iface][prop]


def tzdict(tz):
    if tz is None:
        return {}
    return {'offset': GLib.Variant('i', tz[0]), 'dst-offset': GLib.Variant('i', tz[1]),
            'leap-seconds': GLib.Variant('i', 0)}


def owner(bus, name):
    try:
        bus.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'GetNameOwner',
                       GLib.Variant('(s)', (name,)), None, Gio.DBusCallFlags.NONE, 1000, None)
        return True
    except GLib.Error:
        return False


def wait(cond, seconds=15.0):
    ctx = GLib.MainContext.default()
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if cond():
            return True
        while ctx.iteration(False):
            pass
        time.sleep(0.02)
    return cond()


def spin(seconds):
    wait(lambda: False, seconds)


class Run:
    def __init__(self, daemon, tmp, std, auto, zone):
        self.std = std
        self.tmp = tmp
        std.zone = zone
        std.sets.clear()
        std.notes.clear()
        self.keyfile = os.path.join(tmp, 'config', 'glib-2.0', 'settings', 'keyfile')
        os.makedirs(os.path.dirname(self.keyfile), exist_ok=True)
        self.write(auto)
        env = dict(os.environ, GSETTINGS_BACKEND='keyfile', XDG_CONFIG_HOME=os.path.join(tmp, 'config'),
                   GSETTINGS_SCHEMA_DIR=os.path.join(tmp, 'schemas'), VIBEOS_TIMEZONE_SETTLE_MS='150',
                   VIBEOS_TIMEZONE_RECHECK_MS='1500',
                   DBUS_SYSTEM_BUS_ADDRESS=os.environ['DBUS_SESSION_BUS_ADDRESS'], G_MESSAGES_DEBUG='all',
                   LANGUAGE='C', LC_ALL='C.UTF-8', GIO_USE_VFS='local', GIO_USE_VOLUME_MONITOR='unix')
        self.log = open(os.path.join(tmp, 'daemon.log'), 'a')
        self.log.write('--- %s\n' % CASE)
        self.log.flush()
        self.proc = subprocess.Popen([daemon], env=env, stdout=self.log, stderr=subprocess.STDOUT)

    def write(self, auto):
        with open(self.keyfile + '.new', 'w') as f:
            f.write('[org/gnome/desktop/datetime]\nautomatic-timezone=%s\n' % ('true' if auto else 'false'))
        os.replace(self.keyfile + '.new', self.keyfile)

    def remembered(self):
        k = GLib.KeyFile()
        try:
            k.load_from_file(self.keyfile, GLib.KeyFileFlags.NONE)
            return GLib.Variant.parse(None, k.get_value('vibeos/Timezone', 'network-zone'), None, None).unpack()
        except GLib.Error:
            return None

    def stop(self):
        self.proc.terminate()
        self.proc.wait(5)
        self.log.close()
        spin(0.3)       # what it sent before it went, for this case and not the next


CASE = ''
failed = 0


def check(name, got, want):
    global failed
    if got == want:
        print('PASS %s: %s' % (CASE, name))
    else:
        print('FAIL %s: %s: %r, not %r' % (CASE, name, got, want))
        failed = 1


def case(name):
    global CASE
    CASE = name


def main():
    daemon, srcdir = sys.argv[1], sys.argv[2]
    tmp = tempfile.mkdtemp(prefix='vibeos-timezone-test.')
    try:
        os.makedirs(os.path.join(tmp, 'schemas'))
        with open(os.path.join(tmp, 'schemas', 'org.gnome.desktop.datetime.gschema.xml'), 'w') as f:
            f.write(SCHEMA)
        shutil.copy(os.path.join(srcdir, 'data', 'vibeos.Timezone.gschema.xml'), os.path.join(tmp, 'schemas'))
        subprocess.run(['glib-compile-schemas', os.path.join(tmp, 'schemas')], check=True)
        bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        std = Standin(bus)
        std.mm_start()
        cases(daemon, tmp, std)
    finally:
        log = os.path.join(tmp, 'daemon.log')
        if (failed or os.environ.get('VIBEOS_TIMEZONE_TEST_LOG')) and os.path.exists(log):
            sys.stdout.write(open(log).read())
        shutil.rmtree(tmp)
    sys.exit(failed)


def offset_now(zone):
    t = datetime.datetime.now(zoneinfo.ZoneInfo(zone))
    return int(t.utcoffset().total_seconds() // 60), int(t.dst().total_seconds() // 60)


def ny_now():
    return offset_now('America/New_York')


def iso_at(offset):
    return datetime.datetime.now(datetime.timezone(datetime.timedelta(minutes=offset))).replace(
        microsecond=0).isoformat()


def cases(daemon, tmp, std):
    settled = lambda: bool(std.sets)    # noqa: E731

    case('MCC 425')
    std.add_modem(1, '42501')
    r = Run(daemon, tmp, std, True, 'Europe/Berlin')
    wait(settled)
    spin(0.5)
    check('zone set', std.sets, [('Asia/Jerusalem', False)])
    check('notification', std.notes[:1], [('Time zone changed to Jerusalem', 'GMT+02:00 · From the mobile network',
                                           'vibeos.Settings')])
    check('remembered', r.remembered(), 'Asia/Jerusalem')
    bus = std.bus
    bus.emit_signal(None, '/org/freedesktop/Notifications', NOTIFY, 'ActionInvoked',
                    GLib.Variant('(us)', (1, 'default')))
    wait(lambda: std.opened)
    check('a tap opens Settings\' Date and time', std.opened, [('launch-panel', [('datetime', [])])])
    r.stop()
    std.remove_modem()

    case('MCC 262')
    std.add_modem(1, '26201', tz=(60, 0))
    r = Run(daemon, tmp, std, True, 'Asia/Jerusalem')
    wait(settled)
    spin(0.5)
    check('zone set', std.sets, [('Europe/Berlin', False)])
    r.stop()
    std.remove_modem()

    case('MCC 310 at New York\'s offset')
    std.add_modem(5, '310260', tz=ny_now())
    r = Run(daemon, tmp, std, True, 'Europe/Berlin')
    wait(settled)
    spin(0.5)
    check('zone set', std.sets, [('America/New_York', False)])
    # a drive to Chicago: the network's offset changes with no new registration, and ModemManager's NetworkTimezone
    # stays New York's; the check again (an hour on a phone) asks the modem
    std.modem['time'] = iso_at(offset_now('America/Chicago')[0])
    wait(lambda: len(std.sets) > 1 and len(std.notes) > 1)
    check('the check again: Chicago', std.sets, [('America/New_York', False), ('America/Chicago', False)])
    check('and its notification', [n[0] for n in std.notes], ['Time zone changed to New York',
                                                             'Time zone changed to Chicago'])
    r.stop()
    std.remove_modem()

    case('MCC 310 with no offset')
    std.add_modem(1, '310260')
    r = Run(daemon, tmp, std, True, 'Europe/Berlin')
    spin(1.5)
    check('no change', std.sets, [])
    check('no notification', std.notes, [])
    r.stop()
    std.remove_modem()

    case('no modem')
    r = Run(daemon, tmp, std, True, 'Europe/Berlin')
    spin(1.5)
    check('no change', std.sets, [])
    r.stop()

    case('no ModemManager')
    std.mm_stop()
    r = Run(daemon, tmp, std, True, 'Europe/Berlin')
    spin(1.5)
    check('no change', std.sets, [])
    check('still running', r.proc.poll(), None)
    # ModemManager comes later, with a modem on Israel's network
    std.add_modem(1, '42502')
    std.mm_start()
    wait(settled)
    check('zone set once it comes', std.sets, [('Asia/Jerusalem', False)])
    r.stop()
    std.remove_modem()

    case('modem not registered')
    std.add_modem(2, '42501')           # searching
    r = Run(daemon, tmp, std, True, 'Europe/Berlin')
    spin(1.5)
    check('no change', std.sets, [])
    std.change('Modem.Modem3gpp', reg=1)
    wait(settled)
    check('zone set once registered', std.sets, [('Asia/Jerusalem', False)])
    r.stop()
    std.remove_modem()

    case('switch off')
    std.add_modem(1, '42501')
    r = Run(daemon, tmp, std, False, 'Europe/Berlin')
    spin(1.5)
    check('no change', std.sets, [])
    std.change('Modem.Modem3gpp', code='42503')
    spin(1.0)
    check('no change on a new network', std.sets, [])
    r.write(True)
    wait(settled)
    check('turned on: zone set', std.sets, [('Asia/Jerusalem', False)])
    r.stop()
    std.remove_modem()

    case('roaming from Germany to the United States')
    std.add_modem(1, '26202', tz=(60, 0))
    r = Run(daemon, tmp, std, True, 'Europe/Berlin')
    spin(1.5)
    check('Berlin stays', std.sets, [])
    iso = iso_at(ny_now()[0])
    # out of coverage over the ocean first: unregistered, no code
    std.change('Modem.Modem3gpp', reg=2, code='')
    spin(0.5)
    std.change('Modem.Modem3gpp', reg=5, code='310410', time=iso, signal=40)
    wait(settled)
    spin(0.5)
    check('the new network\'s offset, not Germany\'s', std.sets, [('America/New_York', False)])
    std.change('Modem.Modem3gpp', reg=0, code='')
    std.change('Modem', signal=0)
    spin(1.5)
    check('registration lost: the zone stays', std.sets, [('America/New_York', False)])
    r.stop()
    std.remove_modem()


main()
