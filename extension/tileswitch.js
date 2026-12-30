// A quick settings tile's switch whose real change takes a while: Wi-Fi (NetworkManager), Bluetooth (gsd's rfkill and
// BlueZ), Airplane mode (gsd's rfkill), Mobile data (NetworkManager and ModemManager), Battery Saver
// (power-profiles-daemon), the torch (logind). The owner, 12-30: a tap should change the tile at once, not after the
// backend has done it, and never take several taps.
//
// So, as Android's quick settings do:
//   - a tap shows its state at once (value): the tile flips to it, its usual animation with it, and says it is on its
//     way (pending) until the backend gets there
//   - the backend's states on the way (rfkill coming and going, a device unavailable while it comes up, an adapter's
//     Powered flipping) change nothing shown: what is shown waits for the state the change is for (sync)
//   - the last tap wins: a tap while a change is under way only changes what is wanted; once the change settles, what
//     is wanted then is asked for, once, if the backend is not already there. Taps that end where it started send
//     nothing more
//   - a change that fails, or does not get there in time (timeoutMs), shows the backend's own state again, and
//     onFail(on) is told (the shade's notice: "Bluetooth couldn't turn on")
//   - nothing here asks the backend for anything but a tap's state: a signal only ever settles a change or does nothing
//     (no tile turns a switch by itself), and a change is asked for at most once per tap
//
// Pure: GLib's timeouts (or a test's stand-ins: timers), no shell, so tests/tile-switch.js drives it as it is.
import GLib from 'gi://GLib';

const glibTimers = {
    add: (ms, fn) => GLib.timeout_add(GLib.PRIORITY_DEFAULT, ms, () => {
        fn();
        return GLib.SOURCE_REMOVE;
    }),
    remove: id => GLib.source_remove(id),
    now: () => GLib.get_monotonic_time() / 1000,
};

export class PendingSwitch {
    // @id: the tile's (for the journal and onFail's receiver)
    // @read(): the backend's state now, true or false (null: not known, as a phone without a torch)
    // @apply(on): asks the backend for @on; may return a promise, whose rejection is the change failing (a refusal,
    //   no such device); throwing is failing too
    // @can(): whether a tap can do anything now (a phone without a modem: nothing shown changes)
    // @timeoutMs: how long the backend has to get there
    // @steadyMs: how long it must stay there before the change counts as done (a backend whose state flips back once
    //   on the way: an adapter powered, then not for a moment as rfkill lets it go)
    // @onChange(): what is shown changed; @onFail(on, timedOut): the change to @on did not get there
    // @log(line): the journal's (one line per change, with how long it took)
    constructor({id, read, apply, can = () => true, timeoutMs = 10000, steadyMs = 0, onChange = () => {},
        onFail = () => {}, log = null, timers = glibTimers}) {
        this.id = id;
        this._read = read;
        this._apply = apply;
        this._can = can;
        this._timeoutMs = timeoutMs;
        this._steadyMs = steadyMs;
        this._onChange = onChange;
        this._onFail = onFail;
        this._log = log;
        this._timers = timers;
        this._want = null;              // what the last tap asked for, while a change is under way
        this._sent = null;              // what the backend was asked for and has not got to yet
        this._gen = 0;                  // the request's number: an answer to an older one is let be
        this._timeoutId = 0;
        this._steadyId = 0;
        this._since = 0;                // when the first tap of this change came (ms)
        this.applied = 0;               // the requests made, for the tests
    }

    // the state a tap asked for while the change is under way, else null
    get pending() {
        return this._want;
    }

    // what the tile shows: the last tap's state while it is pending, the backend's otherwise
    get value() {
        return this._want ?? this._read();
    }

    // a tap: the other state from the one shown. false if it can do nothing (no device)
    toggle() {
        return this.set(!this.value);
    }

    // the user asks for @on
    set(on) {
        on = !!on;
        if (this._want === null) {
            if (!this._can() || on === this._read())
                return false;
            this._since = this._now();
        }
        if (on === this._want)
            return true;
        this._want = on;
        // with a change under way it settles first; what is wanted then is asked for (_settle)
        if (this._sent === null)
            this._send(on);
        this._onChange();
        return true;
    }

    // The backend's state changed, or may have: settled once it is at the state asked for (and has stayed there
    // steadyMs). Nothing else: what is shown stays the tap's while it is on its way, and nothing is asked for.
    sync() {
        if (this._sent === null)
            return;
        if (this._read() !== this._sent) {
            this._clear('_steadyId');
            return;
        }
        if (this._steadyMs <= 0) {
            this._settle();
            return;
        }
        this._steadyId ||= this._timers.add(this._steadyMs, () => {
            this._steadyId = 0;
            if (this._sent !== null && this._read() === this._sent)
                this._settle();
        });
    }

    // the backend says the change failed (a device's FAILED state): as a refusal of the request under way
    fail(error = null) {
        this._failed(this._gen, error);
    }

    destroy() {
        this._gen++;
        this._clear('_timeoutId');
        this._clear('_steadyId');
        this._want = this._sent = null;
    }

    _now() {
        return this._timers.now?.() ?? Date.now();
    }

    _clear(key) {
        if (this[key])
            this._timers.remove(this[key]);
        this[key] = 0;
    }

    _send(on) {
        this._sent = on;
        const gen = ++this._gen;
        this.applied++;
        this._clear('_steadyId');
        this._clear('_timeoutId');
        this._timeoutId = this._timers.add(this._timeoutMs, () => {
            this._timeoutId = 0;
            this._failed(gen, null, true);
        });
        let result;
        try {
            result = this._apply(on);
        } catch (e) {
            this._failed(gen, e);
            return;
        }
        // its answer: a backend that says nothing new when it is already there is looked at again
        result?.then?.(() => {
            if (gen === this._gen)
                this.sync();
        }, e => this._failed(gen, e));
    }

    _settle() {
        this._clear('_timeoutId');
        this._clear('_steadyId');
        const got = this._sent;
        this._sent = null;
        if (this._want !== null && this._want !== this._read()) {
            // the last tap's state, asked for now that the change before it is done: once
            this._send(this._want);
            return;
        }
        this._want = null;
        this._log?.(`${this.id}: ${got ? 'on' : 'off'}, there in ${Math.round(this._now() - this._since)} ms`);
        this._onChange();
    }

    _failed(gen, error, timedOut = false) {
        if (gen !== this._gen || this._sent === null)
            return;
        const target = this._sent;
        // there after all (a refusal of what was already done)
        if (this._read() === target) {
            this._settle();
            return;
        }
        this._clear('_timeoutId');
        this._clear('_steadyId');
        this._sent = null;
        const want = this._want;
        this._want = null;
        const real = this._read();
        if (want !== null && want !== target) {
            // the last tap went back meanwhile: asked for if the backend is not there, else nothing to tell
            if (real !== want && real !== null) {
                this._want = want;
                this._send(want);
                return;
            }
            this._onChange();
            return;
        }
        const why = timedOut ? `not there after ${this._timeoutMs} ms` : `failed: ${error?.message ?? error}`;
        this._log?.(`${this.id}: ${target ? 'on' : 'off'} ${why}; ${real === null ? 'unknown' : real ? 'on' : 'off'}`);
        this._onChange();
        this._onFail(target, timedOut);
    }
}
