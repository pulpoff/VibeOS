// brightness-nolight.js: run by brightness-auto.sh (brightness-auto.sh SOURCE_DIR brightness-nolight.js), beside GNOME
// Shell's misc/brightnessManager.js and misc/signalTracker.js and brightness.js (ext/), with a stand-in backlight and a
// stand-in iio-sensor-proxy whose light sensor comes and goes.
//
// The Galaxy S22 (12-27): iio-sensor-proxy runs without a light sensor until the sensor hub is up, or for a whole boot
// when it does not come up. gsd-power claims the light with auto on, sensor or not, sends no target without one, and
// keeps the last one it sent once the light has gone. iio-sensor-proxy (VibeOS's, since 3.9-1+vibeos1) tells every
// client when the light comes or goes; it takes a claim of a light it does not have, and sends no reading for it.
//
//   none      auto on, no light: nothing claimed, nothing written, the shell's own auto brightness off; the slider
//             sets the backlight, and nothing moves it after
//   appears   the light found: the shell claims it; the first reading that holds leaves the level as it is; a
//             brighter room eases it up
//   gone      the light gone during an ease, gsd-power's target still set: the ease stops, the light let go, nothing
//             written after; the slider sets the backlight, and auto does not take it as a distance
//   back      the light found again: claimed again, the first reading that holds leaves the level as the user set it
//   restart   iio-sensor-proxy started again without a light: nothing claimed from the new one, nothing written
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import GObject from 'gi://GObject';
import System from 'system';

Math.clamp ??= (x, lower, upper) => Math.min(Math.max(x, lower), upper);
globalThis._ = s => s;
// the shell's code uses iterator helpers (SpiderMonkey 131 on): an older gjs (a desk's, with SHELL_LIB) gets them
const IteratorPrototype = Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]()));
IteratorPrototype.forEach ??= function (fn) {
    let i = 0;
    for (const v of this)
        fn(v, i++);
};
IteratorPrototype.map ??= function* (fn) {
    let i = 0;
    for (const v of this)
        yield fn(v, i++);
};
IteratorPrototype.filter ??= function* (fn) {
    let i = 0;
    for (const v of this) {
        if (fn(v, i++))
            yield v;
    }
};
GLib.timeout_add_once ??= (priority, ms, fn) => GLib.timeout_add(priority, ms, () => {
    fn();
    return GLib.SOURCE_REMOVE;
});

const DIR = GLib.path_get_dirname(GLib.filename_from_uri(import.meta.url)[0]);
const SignalTracker = await import(`file://${DIR}/misc/signalTracker.js`);
GObject.Object.prototype.connectObject = function (...args) {
    SignalTracker.connectObject(this, ...args);
};
GObject.Object.prototype.disconnectObject = function (...args) {
    SignalTracker.disconnectObject(this, ...args);
};

const SETTLE = Number(GLib.getenv('LIGHT_SETTLE_MS') ?? 500);
const SLOW = SETTLE > 500 ? 4 : 1;      // an emulated (qemu) build

let failures = 0;
function check(name, ok, detail = '') {
    print(`${ok ? 'PASS' : 'FAIL'} ${name}${detail ? ` (${detail})` : ''}`);
    if (!ok)
        failures++;
}

// waits on the main loop with the JS stack unwound, so that brightness.js's promises run meanwhile
function spin(ms) {
    return new Promise(resolve => GLib.timeout_add(GLib.PRIORITY_DEFAULT, ms * SLOW, () => {
        resolve();
        return GLib.SOURCE_REMOVE;
    }));
}

// COND() once it holds, or false after MS
async function until(cond, ms) {
    const end = GLib.get_monotonic_time() + ms * SLOW * 1000;
    while (!cond()) {
        if (GLib.get_monotonic_time() > end)
            return false;
        await spin(20);
    }
    return true;
}

// ---- the panel: 255 steps, mutter's minimum 2, every value written ----------------------------------------------
const panel = {max: 255, min: 2, raw: 71, writes: []};
const Backlight = GObject.registerClass({
    GTypeName: 'TestBacklight',
    Properties: {
        'brightness': GObject.ParamSpec.int('brightness', null, null, GObject.ParamFlags.READWRITE, -1, 100000, 0),
    },
}, class Backlight extends GObject.Object {
    constructor() {
        super();
        this._value = panel.raw;
    }

    get brightnessMin() {
        return panel.min;
    }

    get brightnessMax() {
        return panel.max;
    }

    get brightness() {
        return this._value;
    }

    set brightness(v) {
        v = Math.clamp(v, panel.min, panel.max);
        if (v === this._value)
            return;
        this._value = v;
        panel.raw = v;
        panel.writes.push(v);
        this.notify('brightness');
    }
});

const backlight = new Backlight();
const monitor = {
    get_backlight: () => backlight, is_active: () => true, get_vendor: () => null, get_product: () => null,
    get_serial: () => null, get_color_mode_string: () => 'default', get_connector: () => 'DSI-1',
    get_display_name: () => 'Built-in display',
};
const logical = {get_monitors: () => [monitor], get_number: () => 0};
const MonitorManager = GObject.registerClass({
    GTypeName: 'TestMonitorManager',
    Signals: {'monitors-changed': {}},
}, class MonitorManager extends GObject.Object {
    get_logical_monitors() {
        return [logical];
    }
});
const monitorManager = new MonitorManager();
const persistent = new Map([['brightnesses', new GLib.Variant('a(sssssd)', [['', '', '', 'default', 'DSI-1', 0.5]])]]);
globalThis.global = {
    backend: {
        get_monitor_manager: () => monitorManager,
        get_current_logical_monitor: () => logical,
    },
    get_persistent_state: (type, name) => persistent.get(name) ?? null,
    set_persistent_state: (name, value) => persistent.set(name, value),
    connect_after: () => 0,
};

// ---- iio-sensor-proxy: a process of its own (a bus connection); its light comes and goes ------------------------
const SENSOR_BUS = 'net.hadess.SensorProxy';
const SENSOR_PATH = '/net/hadess/SensorProxy';
const SENSOR_XML = `<node><interface name="net.hadess.SensorProxy">
  <method name="ClaimLight"/><method name="ReleaseLight"/>
  <property name="HasAmbientLight" type="b" access="read"/>
  <property name="LightLevelUnit" type="s" access="read"/>
  <property name="LightLevel" type="d" access="read"/>
</interface></node>`;
const address = GLib.getenv('DBUS_SYSTEM_BUS_ADDRESS');
let sensor = null;
const claims = [], releases = [];
let starts = 0;

async function startSensor(has) {
    const conn = Gio.DBusConnection.new_for_address_sync(address,
        Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, null, null);
    const s = {conn, start: ++starts, has, level: 0, unit: 'vendor', read: false, clients: new Set(), waiting: []};
    s.iface = Gio.DBusExportedObject.wrapJSObject(SENSOR_XML, {
        ClaimLightAsync(_params, invocation) {
            const sender = invocation.get_sender();
            claims.push([sender, s.start]);
            s.clients.add(sender);
            // with the light: the claim returns with its first reading; without: at once (iio-sensor-proxy.c's
            // handle_generic_method for a driver it does not have)
            if (s.read || !s.has)
                invocation.return_value(null);
            else
                s.waiting.push(invocation);
        },
        ReleaseLightAsync(_params, invocation) {
            releases.push([invocation.get_sender(), s.start]);
            s.clients.delete(invocation.get_sender());
            invocation.return_value(null);
        },
        get HasAmbientLight() {
            return s.has;
        },
        get LightLevelUnit() {
            return s.unit;
        },
        get LightLevel() {
            return s.level;
        },
    });
    s.iface.export(conn, SENSOR_PATH);
    let owned = false;
    Gio.bus_own_name_on_connection(conn, SENSOR_BUS, Gio.BusNameOwnerFlags.NONE, () => (owned = true), null);
    await until(() => owned, 2000);
    sensor = s;
}

function sendToClaimants(props) {
    for (const client of sensor.clients) {
        sensor.conn.emit_signal(client, SENSOR_PATH, 'org.freedesktop.DBus.Properties', 'PropertiesChanged',
            new GLib.Variant('(sa{sv}as)', [SENSOR_BUS, props, []]));
    }
    sensor.conn.flush_sync(null);
}

function read(lux) {
    sensor.level = lux;
    sensor.unit = 'lux';
    sensor.read = true;
    sendToClaimants({LightLevelUnit: new GLib.Variant('s', 'lux'), LightLevel: new GLib.Variant('d', lux)});
    for (const invocation of sensor.waiting.splice(0))
        invocation.return_value(null);
}

// the light found or gone: HasAmbientLight to every client on the bus (the vibeos1 patch's send_has_sensor_broadcast),
// and found, its Has property and LightLevel as it is to the claimants (send_driver_changed_dbus_event)
function light(has) {
    sensor.has = has;
    if (!has) {
        sensor.read = false;
        sensor.level = 0;
        sensor.unit = 'vendor';
    }
    sensor.conn.emit_signal(null, SENSOR_PATH, 'org.freedesktop.DBus.Properties', 'PropertiesChanged',
        new GLib.Variant('(sa{sv}as)', [SENSOR_BUS, {HasAmbientLight: new GLib.Variant('b', has)}, []]));
    if (has) {
        sendToClaimants({HasAmbientLight: new GLib.Variant('b', true), LightLevelUnit: new GLib.Variant('s', 'vendor'),
            LightLevel: new GLib.Variant('d', 0)});
    }
    sensor.conn.flush_sync(null);
}

function crash() {
    sensor.conn.close_sync(null);
    sensor = null;
}

const shell = Gio.DBus.system.get_unique_name();
const shellClaims = start => claims.filter(([c, s]) => c === shell && s === start).length;
const shellReleases = start => releases.filter(([c, s]) => c === shell && s === start).length;

// ---- the shell ------------------------------------------------------------------------------------------------
const Main = await import(`file://${DIR}/ui/main.js`);
const {BrightnessManager} = await import(`file://${DIR}/misc/brightnessManager.js`);
const {Brightness} = await import(`file://${DIR}/ext/brightness.js`);
const power = new Gio.Settings({schema_id: 'org.gnome.settings-daemon.plugins.power'});

const curve = lux => 0.105 + 0.2 * Math.log10(1 + lux);
const written = from => panel.writes.slice(from).join(',') || 'nothing';
// the backlight for a slider level, on brightness.js's curve
const rawFor = v => Math.max(Math.round(2 + 253 * Math.clamp(v, 0, 1) ** 1.9), 2);

// ---- none
await startSensor(false);
power.set_boolean('ambient-enabled', true);
const manager = new BrightnessManager();
Main.setBrightnessManager(manager);
const brightness = new Brightness();
await spin(300);
const level = () => manager.globalScale.value;
check('none: started: the backlight kept as it is', panel.raw === 71 && panel.writes.length === 0,
    `backlight ${panel.raw}, written ${written(0)}`);
// a target of gsd-power's (one kept from a light before, or from a start on another sensor): auto has no light
manager.autoBrightnessTarget = 0.6;
await spin(SETTLE + 400);
check('none: auto on, no light: nothing claimed', shellClaims(1) === 0, `${shellClaims(1)} claims`);
check('none: ... nothing written', panel.writes.length === 0, `written ${written(0)}`);
check('none: ... the shell\'s own auto brightness off', manager._abTarget === -1, `${manager._abTarget}`);
let from = panel.writes.length;
manager.globalScale.value = 0.5;
await spin(300);
check('none: the slider sets the backlight', panel.raw === rawFor(0.5), `backlight ${panel.raw}, wanted ` +
    `${rawFor(0.5)}, written ${written(from)}`);
from = panel.writes.length;
await spin(SETTLE + 400);
check('none: ... and nothing moves it after', panel.writes.length === from, `written ${written(from)}`);

// ---- appears
light(true);
check('appears: the light found: the shell claims it', await until(() => shellClaims(1) === 1, 2000),
    `${shellClaims(1)} claims`);
from = panel.writes.length;
read(100);
await spin(SETTLE + 600);
check('appears: the first reading that holds leaves the level as it is', panel.writes.length === from &&
    Math.abs(level() - 0.5) < 1e-6, `${level().toFixed(3)}, written ${written(from)}`);
read(3000);
const brighter = Math.clamp(0.5 + curve(3000) - curve(100), 0, 1);
check('appears: a brighter room eases it up', await until(() => level() > 0.55, 4000),
    `${level().toFixed(3)}, on the way to ${brighter.toFixed(3)}`);

// ---- gone
light(false);
await spin(100);
const rawGone = panel.raw;
from = panel.writes.length;
await spin(1500);
check('gone: the light gone during an ease: the ease stops, nothing written after', panel.writes.length === from &&
    panel.raw === rawGone, `written ${written(from)}`);
check('gone: ... the light let go', await until(() => shellReleases(1) === 1, 2000), `${shellReleases(1)} releases`);
check('gone: ... gsd-power\'s target still set, the shell\'s own auto brightness off',
    manager.autoBrightnessTarget === 0.6 && manager._abTarget === -1,
    `gsd-power ${manager.autoBrightnessTarget}, shell ${manager._abTarget}`);
const kept = brightness._offset;
manager.globalScale.value = 0.35;
await spin(SETTLE + 400);
check('gone: the slider sets the backlight', panel.raw === rawFor(0.35), `backlight ${panel.raw}, wanted ` +
    `${rawFor(0.35)}`);
check('gone: ... not taken as a distance from auto\'s curve', brightness._offset === kept,
    `${brightness._offset} was ${kept}`);

// ---- back
light(true);
check('back: the light found again: claimed again', await until(() => shellClaims(1) === 2, 2000),
    `${shellClaims(1)} claims`);
from = panel.writes.length;
read(20000);
await spin(SETTLE + 600);
check('back: the first reading that holds leaves the level as the user set it', panel.writes.length === from &&
    Math.abs(level() - 0.35) < 1e-6, `${level().toFixed(3)}, written ${written(from)}`);

// ---- restart
crash();
await spin(300);
from = panel.writes.length;
await startSensor(false);
await spin(SETTLE + 600);
check('restart: started again without a light: nothing claimed from it', shellClaims(2) === 0,
    `${shellClaims(2)} claims`);
check('restart: ... nothing written', panel.writes.length === from, `written ${written(from)}`);
manager.globalScale.value = 0.6;
await spin(300);
check('restart: the slider sets the backlight', panel.raw === rawFor(0.6), `backlight ${panel.raw}, wanted ` +
    `${rawFor(0.6)}`);

brightness.destroy();
manager._setState = () => {};
print(failures ? `${failures} FAILED` : 'all passed');
System.exit(failures ? 1 : 0);
