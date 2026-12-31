// Where a frame's time on the shell's main thread goes, for measuring on a device: on while the file
// vibeos-frame-profile is in the session's runtime directory (flagfile.js; framelog.js keeps the switch). Off, nothing
// is connected or wrapped. On, the thread's own CPU time (/proc/thread-self/schedstat, so a busy machine's other work
// is not counted) is read at each step of mutter's frame (clutter-stage-view.c): a frame starts where the one before
// ended, so "before" is what ran between them, the input events, the timelines and the laters (the shade's _apply
// among them) included; then the layout, the paint, and "after" (the buffer's swap, the pointer's pick). The shade's
// own steps are timed as they run, and the CPU each frame ended on is read (/proc/thread-self/stat: on a big.LITTLE
// phone, which cluster drew it). Each burst of frames (less than 100 ms apart) is logged as it ends: the frames'
// main-thread time (mean, median, 95th percentile, longest), each step's mean, and how many frames ended on each CPU.
import GLib from 'gi://GLib';

import {Behind} from './behind.js';
import {NotificationStack} from './notifications.js';
import {QSPanel} from './qs.js';
import {Shade} from './shade.js';

const BURST_GAP_US = 100000;
const MIN_FRAMES = 5;
// what is timed on its own, by the name it is logged as: [prototype, method, name]
const PROBES = [
    [Shade.prototype, '_updateDrag', 'drag'],
    [Shade.prototype, '_apply', 'apply'],
    [QSPanel.prototype, 'layoutFor', 'qs'],
    [NotificationStack.prototype, 'layoutFor', 'stack'],
    [Behind.prototype, 'setBlur', 'blur'],
];
export const STEPS = ['before', 'layout', 'paint', 'after'];
export const PROBE_NAMES = PROBES.map(p => p[2]);

const decoder = new TextDecoder();

// the main thread's CPU time, µs
export function threadCpuUs() {
    const [, bytes] = GLib.file_get_contents('/proc/thread-self/schedstat');
    return Number.parseInt(decoder.decode(bytes)) / 1000;
}

// the CPU the main thread is on now (proc(5): stat's 39th field, the 37th past the command's closing bracket)
export function threadCpu() {
    const [, bytes] = GLib.file_get_contents('/proc/thread-self/stat');
    const text = decoder.decode(bytes);
    return Number.parseInt(text.slice(text.lastIndexOf(')') + 2).split(' ')[36]);
}

export class FrameProfile {
    // @onBurst(frames) as each burst ends, or null to keep every frame (frames)
    constructor(onBurst = null) {
        this._onBurst = onBurst;
        this.frames = [];
        this._burst = [];
        this._lastEnd = 0;              // the last frame's end: wall µs, and the thread's CPU µs
        this._lastCpu = 0;
        this._cur = this._newFrame();
        this._flushId = 0;
        this._readUs = this._readCost();
        const stage = global.stage;
        this._ids = [
            stage.connect('before-update', () => {
                this._cur.marks.update = threadCpuUs();
            }),
            stage.connect('prepare-frame', () => {
                this._cur.marks.prepare = threadCpuUs();
            }),
            stage.connect('before-paint', () => {
                this._cur.marks.paint = threadCpuUs();
            }),
            stage.connect('after-paint', () => {
                this._cur.marks.painted = threadCpuUs();
            }),
            stage.connect('after-update', () => this._frameDone()),
        ];
        this._wrapped = [];
        for (const [proto, method, name] of PROBES) {
            const own = Object.prototype.hasOwnProperty.call(proto, method);
            const original = proto[method];
            const self = this;
            proto[method] = function (...args) {
                const t0 = threadCpuUs();
                try {
                    return original.apply(this, args);
                } finally {
                    self._cur.probes[name] += threadCpuUs() - t0;
                    self._cur.calls[name]++;
                }
            };
            this._wrapped.push([proto, method, own, original]);
        }
    }

    // what one read of the thread's time costs, µs (each frame has six, and two for each probe's call)
    _readCost() {
        const t0 = threadCpuUs();
        for (let i = 0; i < 50; i++)
            threadCpuUs();
        return (threadCpuUs() - t0) / 51;
    }

    get readUs() {
        return this._readUs;
    }

    _newFrame() {
        return {
            marks: {update: 0, prepare: 0, paint: 0, painted: 0},
            probes: Object.fromEntries(PROBE_NAMES.map(n => [n, 0])),
            calls: Object.fromEntries(PROBE_NAMES.map(n => [n, 0])),
        };
    }

    _frameDone() {
        const cpu = threadCpuUs(), now = GLib.get_monotonic_time();
        const {marks, probes, calls} = this._cur;
        this._cur = this._newFrame();
        if (!marks.update)
            return;
        // a frame right after a still moment has no "before" of its own: what ran then was no part of it
        const follows = this._lastEnd && now - this._lastEnd < BURST_GAP_US;
        const painted = marks.paint > 0;
        const frame = {
            end: now,
            before: follows ? marks.update - this._lastCpu : NaN,
            layout: (marks.prepare || marks.update) - marks.update,
            paint: painted ? marks.painted - marks.paint : 0,
            after: cpu - (painted ? marks.painted : marks.prepare || marks.update),
            painted,
            probes,
            calls,
            cpu: threadCpu(),
        };
        frame.total = (follows ? cpu - this._lastCpu : cpu - marks.update);
        this._lastEnd = now;
        this._lastCpu = cpu;
        if (!this._onBurst) {
            this.frames.push(frame);
            return;
        }
        if (!follows)
            this._flush();
        this._burst.push(frame);
        this._scheduleFlush();
    }

    _scheduleFlush() {
        if (this._flushId)
            return;
        this._flushId = GLib.timeout_add(GLib.PRIORITY_LOW, BURST_GAP_US / 1000, () => {
            if (GLib.get_monotonic_time() - this._lastEnd <= BURST_GAP_US)
                return GLib.SOURCE_CONTINUE;
            this._flushId = 0;
            this._flush();
            return GLib.SOURCE_REMOVE;
        });
    }

    _flush() {
        const burst = this._burst;
        this._burst = [];
        if (burst.length >= MIN_FRAMES)
            this._onBurst(burst);
    }

    destroy() {
        this._flush();
        if (this._flushId)
            GLib.source_remove(this._flushId);
        this._flushId = 0;
        for (const id of this._ids)
            global.stage.disconnect(id);
        this._ids = [];
        for (const [proto, method, own, original] of this._wrapped) {
            if (own)
                proto[method] = original;
            else
                delete proto[method];
        }
        this._wrapped = [];
    }
}

const mean = a => a.length ? a.reduce((s, v) => s + v, 0) / a.length : 0;
const at = (sorted, p) => sorted.length ? sorted[Math.min(sorted.length - 1, Math.floor(sorted.length * p))] : 0;

// @frames' main-thread time, ms: the whole frame's (frames with a "before": those that follow another) and each step's
export function summarize(frames) {
    const whole = frames.filter(f => !Number.isNaN(f.before));
    const totals = whole.map(f => f.total / 1000).sort((x, y) => x - y);
    const painted = frames.filter(f => f.painted);
    return {
        frames: frames.length,
        painted: painted.length,
        total: {mean: mean(totals), p50: at(totals, 0.5), p95: at(totals, 0.95), max: totals.at(-1) ?? 0},
        steps: {
            before: mean(whole.map(f => f.before / 1000)),
            layout: mean(frames.map(f => f.layout / 1000)),
            paint: mean(painted.map(f => f.paint / 1000)),
            after: mean(frames.map(f => f.after / 1000)),
        },
        probes: Object.fromEntries(PROBE_NAMES.map(n => [n, mean(frames.map(f => f.probes[n] / 1000))])),
        calls: Object.fromEntries(PROBE_NAMES.map(n => [n, mean(frames.map(f => f.calls[n]))])),
        cpus: frames.reduce((c, f) => {
            c[f.cpu] = (c[f.cpu] ?? 0) + 1;
            return c;
        }, {}),
    };
}

export function describe(s) {
    const f = v => v.toFixed(2);
    return `${s.frames} frames (${s.painted} painted), main thread ${f(s.total.mean)} ms a frame (median ` +
        `${f(s.total.p50)}, p95 ${f(s.total.p95)}, max ${f(s.total.max)}): ` +
        STEPS.map(n => `${n} ${f(s.steps[n])}`).join(', ') + '; of it ' +
        PROBE_NAMES.map(n => `${n} ${f(s.probes[n])}`).join(', ') + ' ms; frames on CPU ' +
        Object.entries(s.cpus).map(([cpu, n]) => `${cpu}:${n}`).join(' ');
}
