// The quick settings switches that take a while (tileswitch.js, tile-switch.sh), against stand-ins of the backends
// state.js drives: NetworkManager's WirelessEnabled (its answer and its notify late, as on a Galaxy S10e: 2.5 s), gsd's
// rfkill and BlueZ for Bluetooth (an adapter powered, unpowered for a moment, powered again), gsd's rfkill for
// Airplane mode (its AirplaneMode flapping as each radio goes), a modem's bearer. Time is the test's own clock: every
// wait is exact, nothing sleeps.
//
//   instant    a tap shows its state at once (the tile is drawn from value), and the backend is asked once; before,
//              the tile was drawn from the backend's state, which came 2.5 s later: both measured
//   coalesce   the backend's states on the way (a device unavailable, rfkill and Powered flapping) change nothing
//              shown; it settles at the state asked for, once it has stayed there
//   last tap   a tap while a change is under way only changes what is shown and wanted; once the change settles,
//              the last tap's state is asked for, once; taps that end where the change goes ask nothing more
//   rollback   a refusal, or no change in time, shows the backend's state again and tells onFail once; a refusal
//              after the last tap went back tells nothing
//   no loop    the backend changing by itself, before, during or after a change, asks for nothing: a request comes
//              only from a tap
//   nothing    a tap that can do nothing (no modem; mobile data with Airplane mode on) changes nothing shown
import System from 'system';

import {PendingSwitch} from './tileswitch.js';

let failures = 0;
function check(name, got, want) {
    const ok = JSON.stringify(got) === JSON.stringify(want);
    print(ok ? 'PASS' : 'FAIL', name, ok ? '' : `got ${JSON.stringify(got)}, want ${JSON.stringify(want)}`);
    if (!ok)
        failures++;
}

// --- the test's clock: timeouts in order, the promises' jobs run after each
class Clock {
    constructor() {
        this.t = 0;
        this._next = 1;
        this._queue = new Map();
    }

    now() {
        return this.t;
    }

    add(ms, fn) {
        const id = this._next++;
        this._queue.set(id, {at: this.t + ms, fn, id});
        return id;
    }

    remove(id) {
        this._queue.delete(id);
    }

    get pending() {
        return this._queue.size;
    }

    async advance(ms) {
        const end = this.t + ms;
        for (;;) {
            await flush();
            const due = [...this._queue.values()].filter(e => e.at <= end).sort((a, b) => a.at - b.at || a.id - b.id);
            if (!due.length)
                break;
            const e = due[0];
            this._queue.delete(e.id);
            this.t = e.at;
            e.fn();
        }
        this.t = end;
        await flush();
    }
}

async function flush() {
    for (let i = 0; i < 20; i++)
        await null;
}

// --- the backends. Each says when its state changes (onNotify, as a GObject notify or PropertiesChanged would), and
// counts what it was asked for.

// NetworkManager's WirelessEnabled: set, it changes after notifyMs (polkit, the radio brought up or down, the state
// file), the answer after replyMs; on the way the Wi-Fi device goes UNAVAILABLE, DISCONNECTED (notifies that change
// nothing of WirelessEnabled). refuse: the answer is an error and nothing changes
class StandInNM {
    constructor(clock, {notifyMs = 2500, replyMs = 2510, refuse = false, never = false} = {}) {
        Object.assign(this, {clock, notifyMs, replyMs, refuse, never});
        this.wireless_enabled = false;
        this.device = 'unavailable';
        this.asked = [];
        this.onNotify = () => {};
    }

    setWirelessEnabled(on) {
        this.asked.push(on);
        return new Promise((resolve, reject) => {
            if (this.refuse) {
                this.clock.add(this.replyMs, () => reject(new Error('org.freedesktop.NetworkManager.PermissionDenied')));
                return;
            }
            if (!this.never) {
                // the device on its way: notifies before the property's
                this.clock.add(this.notifyMs / 3, () => this._device(on ? 'unavailable' : 'deactivating'));
                this.clock.add(this.notifyMs * 2 / 3, () => this._device(on ? 'disconnected' : 'unavailable'));
                this.clock.add(this.notifyMs, () => {
                    this.wireless_enabled = on;
                    this.onNotify();
                });
            }
            this.clock.add(this.replyMs, () => resolve());
        });
    }

    _device(state) {
        this.device = state;
        this.onNotify();
    }

    // someone else (Settings, Airplane mode) turns it
    external(on) {
        this.wireless_enabled = on;
        this.onNotify();
    }
}

// Bluetooth: gsd's rfkill answers at once; the adapter's Powered (GnomeBluetooth's default-adapter-powered) comes on
// at 400 ms, goes off for a moment at 450 and on again at 600 (the radio let go by rfkill, its firmware loaded); off
// goes off at 200
class StandInBluetooth {
    constructor(clock, {flap = true} = {}) {
        this.clock = clock;
        this.flap = flap;
        this.powered = false;
        this.asked = [];
        this.onNotify = () => {};
    }

    setBluetooth(on) {
        this.asked.push(on);
        const steps = on ? this.flap ? [[400, true], [450, false], [600, true]] : [[400, true]] : [[200, false]];
        for (const [ms, powered] of steps) {
            this.clock.add(ms, () => {
                this.powered = powered;
                this.onNotify();
            });
        }
        return new Promise(resolve => this.clock.add(5, resolve));
    }
}

// Airplane mode: gsd's rfkill's AirplaneMode follows the radios as each goes: on at 100, off at 150 (one not blocked
// yet), on at 400
class StandInAirplane {
    constructor(clock) {
        this.clock = clock;
        this.airplane = false;
        this.asked = [];
        this.onNotify = () => {};
    }

    setAirplane(on) {
        this.asked.push(on);
        for (const [ms, v] of [[100, on], [150, !on], [400, on]]) {
            this.clock.add(ms, () => {
                this.airplane = v;
                this.onNotify();
            });
        }
        return new Promise(resolve => this.clock.add(5, resolve));
    }
}

// a switch on a stand-in, as state.js makes one, and a stand-in tile drawn at every change (state 'changed'): the
// values it showed, and when
function rig(clock, backend, {read, apply, can, timeoutMs = 10000, steadyMs = 0}) {
    const shown = [];
    const failed = [];
    const sw = new PendingSwitch({
        id: 'test', read, apply, can, timeoutMs, steadyMs, timers: clock,
        onChange: () => draw(),
        onFail: (on, timedOut) => failed.push({on, timedOut, at: clock.t}),
    });
    // the tile is drawn on each of the state's changes: the switch's and the backend's
    const draw = () => {
        const v = sw.value;
        if (shown.at(-1)?.v !== v || shown.at(-1)?.pending !== sw.pending)
            shown.push({v, pending: sw.pending, at: clock.t});
    };
    backend.onNotify = () => {
        sw.sync();
        draw();
    };
    draw();
    // the values shown one after the other (a pending one and the same settled are one)
    const values = () => shown.map(s => s.v).filter((v, i, all) => i === 0 || v !== all[i - 1]);
    return {sw, shown, failed, values};
}

function wifiRig(clock, nm, params = {}) {
    return rig(clock, nm, {read: () => nm.wireless_enabled, apply: on => nm.setWirelessEnabled(on), ...params});
}

// --- instant: the Wi-Fi tile, NetworkManager 2.5 s late
{
    const clock = new Clock(), nm = new StandInNM(clock);
    const {sw, shown} = wifiRig(clock, nm);
    // before (the tile drawn from the backend's state, state.js's wifi.enabled) and now (from the switch's value):
    // when each first shows the tap's state
    let before = null, after = null;
    const watch = () => {
        before ??= nm.wireless_enabled ? clock.t : null;
        after ??= sw.value ? clock.t : null;
    };
    const was = nm.onNotify;
    nm.onNotify = () => {
        was();
        watch();
    };
    const tapAt = clock.t;
    check('instant: a tap is taken', sw.toggle(), true);
    watch();
    check('instant: shown on at the tap, pending', [sw.value, sw.pending], [true, true]);
    check('instant: NetworkManager asked once', nm.asked, [true]);
    await clock.advance(1000);
    check('instant: still on while NetworkManager is on its way', [sw.value, sw.pending], [true, true]);
    await clock.advance(2000);
    check('instant: settled once NetworkManager is there', [sw.value, sw.pending, nm.wireless_enabled],
        [true, null, true]);
    check('instant: what the tile showed: off, on (pending), on', shown.map(s => [s.v, s.pending]),
        [[false, null], [true, true], [true, null]]);
    check('instant: NetworkManager still asked once', nm.asked, [true]);
    const ms = {before: before - tapAt, after: after - tapAt};
    print(`INFO tap to the tile's change, NetworkManager's notify 2500 ms late: before ${ms.before} ms ` +
        `(drawn from wifi.enabled), now ${ms.after} ms (drawn from the switch)`);
    check('instant: the tile changes at the tap, not 2.5 s later', ms, {before: 2500, after: 0});
    check('instant: no timeout left', clock.pending, 0);
}

// --- coalesce: the device's states on the way up change nothing shown
{
    const clock = new Clock(), nm = new StandInNM(clock, {notifyMs: 3000, replyMs: 3000});
    const {sw, values} = wifiRig(clock, nm);
    sw.toggle();
    await clock.advance(5000);
    check('coalesce: Wi-Fi\'s device went unavailable and disconnected on the way', nm.device, 'disconnected');
    check('coalesce: ... the tile showed off, then on only', values(), [false, true]);
}
// Bluetooth: Powered on, off for a moment, on again: held until it has stayed on 300 ms
{
    const clock = new Clock(), bt = new StandInBluetooth(clock);
    const {sw, shown} = rig(clock, bt, {read: () => bt.powered, apply: on => bt.setBluetooth(on), steadyMs: 300});
    sw.toggle();
    await clock.advance(460);
    check('coalesce: Bluetooth powered, then not for a moment: still shown on, pending', [bt.powered, sw.value,
        sw.pending], [false, true, true]);
    await clock.advance(2000);
    check('coalesce: ... settled 300 ms after it came on for good', shown.map(s => [s.v, s.pending, s.at]),
        [[false, null, 0], [true, true, 0], [true, null, 900]]);
    check('coalesce: BlueZ asked once', bt.asked, [true]);
}
// Airplane mode: rfkill's AirplaneMode on, off, on
{
    const clock = new Clock(), rf = new StandInAirplane(clock);
    const {sw, values} = rig(clock, rf, {read: () => rf.airplane, apply: on => rf.setAirplane(on), steadyMs: 300});
    sw.toggle();
    await clock.advance(2000);
    check('coalesce: Airplane mode\'s rfkill flapping: shown off, then on only', values(), [false, true]);
    check('coalesce: ... settled, gsd\'s rfkill asked once', [sw.pending, rf.asked], [null, [true]]);
}

// --- last tap: on, then off while on is on its way
{
    const clock = new Clock(), nm = new StandInNM(clock, {notifyMs: 2000, replyMs: 2000});
    const {sw, shown} = wifiRig(clock, nm);
    sw.toggle();
    await clock.advance(500);
    sw.toggle();
    check('last tap: the second tap shows off at once', [sw.value, sw.pending], [false, false]);
    check('last tap: ... and asks nothing while on is on its way', nm.asked, [true]);
    await clock.advance(1600);
    check('last tap: on came: off asked for now, once', nm.asked, [true, false]);
    check('last tap: ... still shown off, pending', [sw.value, sw.pending], [false, false]);
    await clock.advance(3000);
    check('last tap: settled off', [sw.value, sw.pending, nm.wireless_enabled], [false, null, false]);
    check('last tap: the tile never showed on again after the second tap', shown.map(s => [s.v, s.pending]),
        [[false, null], [true, true], [false, false], [false, null]]);
    check('last tap: asked twice in all', nm.asked.length, 2);
}
// on, off, on: the change under way is the last tap's: nothing more
{
    const clock = new Clock(), nm = new StandInNM(clock, {notifyMs: 2000, replyMs: 2000});
    const {sw, values} = wifiRig(clock, nm);
    sw.toggle();
    await clock.advance(200);
    sw.toggle();
    await clock.advance(200);
    sw.toggle();
    await clock.advance(5000);
    check('last tap: three taps: asked on once', nm.asked, [true]);
    check('last tap: ... shown off, on, off, on, settled on', [values(), sw.pending, nm.wireless_enabled],
        [[false, true, false, true], null, true]);
}
// four taps, ending where it started: on asked, then off once it is there
{
    const clock = new Clock(), bt = new StandInBluetooth(clock, {flap: false});
    const {sw} = rig(clock, bt, {read: () => bt.powered, apply: on => bt.setBluetooth(on), steadyMs: 300});
    for (let i = 0; i < 4; i++) {
        sw.toggle();
        await clock.advance(50);
    }
    check('last tap: four quick taps: shown off at once', [sw.value, sw.pending], [false, false]);
    await clock.advance(3000);
    check('last tap: ... on, then off asked, each once; settled off', [bt.asked, sw.pending, bt.powered],
        [[true, false], null, false]);
}

// --- rollback: refused
{
    const clock = new Clock(), nm = new StandInNM(clock, {refuse: true, replyMs: 300});
    const {sw, failed, values} = wifiRig(clock, nm);
    sw.toggle();
    await clock.advance(1000);
    check('rollback: refused: back at the backend\'s state', [sw.value, sw.pending], [false, null]);
    check('rollback: ... told once, not a timeout', failed.map(f => [f.on, f.timedOut, f.at]), [[true, false, 300]]);
    check('rollback: ... the tile showed off, on, off', values(), [false, true, false]);
    await clock.advance(20000);
    check('rollback: ... nothing asked again, no timeout after it', [nm.asked, failed.length, clock.pending],
        [[true], 1, 0]);
}
// not there in time
{
    const clock = new Clock(), nm = new StandInNM(clock, {never: true, replyMs: 50});
    const {sw, failed} = wifiRig(clock, nm, {timeoutMs: 10000});
    sw.toggle();
    await clock.advance(9999);
    check('rollback: still on its way at 9.999 s', [sw.value, sw.pending], [true, true]);
    await clock.advance(1);
    check('rollback: back at 10 s, told as a timeout', [sw.value, sw.pending, failed.map(f => [f.on, f.timedOut])],
        [false, null, [[true, true]]]);
    check('rollback: ... asked once', nm.asked, [true]);
}
// refused after the last tap went back: the backend is where it was wanted, nothing told
{
    const clock = new Clock(), nm = new StandInNM(clock, {refuse: true, replyMs: 1000});
    const {sw, failed} = wifiRig(clock, nm);
    sw.toggle();
    await clock.advance(300);
    sw.toggle();
    await clock.advance(2000);
    check('rollback: refused after a tap back: shown off, nothing told, nothing more asked',
        [sw.value, sw.pending, failed.length, nm.asked], [false, null, 0, [true]]);
}
// a refusal of what was already done: settled, nothing told
{
    const clock = new Clock(), nm = new StandInNM(clock, {notifyMs: 100, replyMs: 200});
    const {sw, failed} = wifiRig(clock, nm);
    nm.setWirelessEnabled = on => {
        nm.asked.push(on);
        clock.add(100, () => nm.external(on));
        return new Promise((resolve, reject) => clock.add(200, () => reject(new Error('late refusal'))));
    };
    sw.toggle();
    await clock.advance(1000);
    check('rollback: a late refusal of a change that got there: settled on, nothing told',
        [sw.value, sw.pending, failed.length], [true, null, 0]);
}
// an apply that throws
{
    const clock = new Clock(), nm = new StandInNM(clock);
    const {sw, failed} = wifiRig(clock, nm);
    nm.setWirelessEnabled = () => {
        throw new Error('no NetworkManager');
    };
    sw.toggle();
    check('rollback: an apply that throws: back at once, told', [sw.value, sw.pending, failed.length],
        [false, null, 1]);
    check('rollback: ... no timeout left', clock.pending, 0);
}

// --- no loop: the backend changing by itself asks for nothing
{
    const clock = new Clock(), nm = new StandInNM(clock, {notifyMs: 500, replyMs: 500});
    const {sw, values} = wifiRig(clock, nm);
    nm.external(true);
    nm.external(false);
    nm.external(true);
    check('no loop: changes from elsewhere are shown as they are, nothing asked', [values(), nm.asked],
        [[false, true, false, true], []]);
    sw.toggle();
    for (let i = 0; i < 50; i++) {
        nm._device(i % 2 ? 'unavailable' : 'disconnected');
        sw.sync();
    }
    await clock.advance(1000);
    check('no loop: fifty notifies on the way: asked once, settled', [nm.asked, sw.value, sw.pending],
        [[false], false, null]);
    nm.external(true);
    await clock.advance(1000);
    nm.external(false);
    nm.external(true);
    await clock.advance(1000);
    check('no loop: the backend going back after it settled: shown as it is, nothing asked',
        [sw.value, sw.pending, nm.asked], [true, null, [false]]);
}
// a change that settled, then flipped back: never asked again
{
    const clock = new Clock(), bt = new StandInBluetooth(clock, {flap: false});
    const {sw} = rig(clock, bt, {read: () => bt.powered, apply: on => bt.setBluetooth(on), steadyMs: 300});
    sw.toggle();
    await clock.advance(1000);
    bt.powered = false;
    bt.onNotify();
    await clock.advance(1000);
    check('no loop: Bluetooth off by itself after it came on: shown off, BlueZ not asked again',
        [sw.value, sw.pending, bt.asked], [false, null, [true]]);
}
// a timeout, then the backend gets there after all: shown as it is, never asked again
{
    const clock = new Clock(), nm = new StandInNM(clock, {notifyMs: 12000, replyMs: 12000});
    const {sw, failed, values} = wifiRig(clock, nm, {timeoutMs: 10000});
    sw.toggle();
    await clock.advance(15000);
    check('no loop: on after its timeout: rolled back at 10 s, then shown on as the backend is',
        [values(), failed.length, nm.asked], [[false, true, false, true], 1, [true]]);
}

// --- nothing: a tap that can do nothing
{
    const clock = new Clock(), nm = new StandInNM(clock);
    let modem = false, airplane = false;
    const {sw, values} = wifiRig(clock, nm, {can: () => modem && !airplane});
    check('nothing: no modem: the tap is not taken', sw.toggle(), false);
    modem = true;
    airplane = true;
    check('nothing: Airplane mode on: the tap is not taken', sw.toggle(), false);
    check('nothing: ... nothing shown, nothing asked', [values(), nm.asked, clock.pending], [[false], [], 0]);
}

// --- an older request's late answer is let be
{
    const clock = new Clock(), nm = new StandInNM(clock, {notifyMs: 100, replyMs: 100});
    const {sw, failed} = wifiRig(clock, nm);
    let first = true;
    const real = nm.setWirelessEnabled.bind(nm);
    nm.setWirelessEnabled = on => {
        if (!first)
            return real(on);
        first = false;
        nm.asked.push(on);
        clock.add(100, () => nm.external(on));
        // its refusal comes after the next request has been made
        return new Promise((resolve, reject) => clock.add(400, () => reject(new Error('stale'))));
    };
    sw.toggle();
    await clock.advance(50);
    sw.toggle();
    await clock.advance(1000);
    check('stale: the first request\'s late refusal changes nothing: settled off, nothing told',
        [sw.value, sw.pending, failed.length, nm.asked], [false, null, 0, [true, false]]);
}

// --- destroyed while pending: nothing more happens
{
    const clock = new Clock(), nm = new StandInNM(clock, {never: true});
    const {sw, failed} = wifiRig(clock, nm);
    sw.toggle();
    sw.destroy();
    await clock.advance(20000);
    check('destroy: no timeout, nothing told', [clock.pending, failed.length, sw.pending], [0, 0, null]);
}

print(failures ? `${failures} FAILED` : 'ALL PASSED');
System.exit(failures ? 1 : 0);
