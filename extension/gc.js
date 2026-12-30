// GJS collects the whole JS heap, in one piece, 10 s after any object made in JS loses its last other reference: an
// actor destroyed, an ease finished, which is nearly every gesture. Here that is a 25-30 ms stop of the shell, and it
// fell in whatever animation ran 10 s later: the next gesture's, a third of the time (2026-11-04). So GJS's timer is
// held off, and the heap is collected once the screen has been still for a moment after drawing.
//
// GJS sets one timer at a time and keeps its id to itself. With none set, letting an object go here sets one, whose id
// is then among the few made between two others made just before and after (a probe). The main context's sources must
// not be gone through for it: the timeout of a D-Bus call is freed by GDBus's own thread as the reply comes in, and a
// source found by its id at that moment is freed twice, which crashed the shell at a later collection (2026-12-29).
// Only a probe's own ids are looked up, and LOOK_MS later: another thread may add a source among them too (GDBus's
// thread the idle that hands a reply to this one, as the replies come in), and by then that idle has run and is gone.
// While one is set (by something let go since it last ran), the probe makes none. So, with none held, there is a probe
// at every still moment and, while drawing, at a frame every PROBE_MS, to be early to let an object go once GJS's
// timer has run (the frame comes before most of what an animation lets go). No frames, no probes: an idle shell gets
// no source of this, and the timer held runs once, LATEST_MS after the last still moment.
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import System from 'system';

const STILL_MS = 300;
const FEW_FRAMES = 8;           // drawn since the last collection: the clock's minute is no gesture
const LATEST_MS = 120000;       // GJS's timer runs this long after the last still moment, whatever is drawn
const LOOK_MS = 10;             // a probe's ids looked up so much later: the idles another thread added among them have run
const AT_MOST = 4;              // ids made during a probe; with more, none is looked up
const PROBE_MS = 200;           // while drawing with none held, probes at frames at least this far apart
const NAME = '[gjs] Garbage Collection';

export class CollectWhenStill {
    constructor() {
        this._held = null;
        this._frames = 0;
        this._painted = 0;
        this._timer = 0;
        this._look = 0;
        this._probed = 0;
        this._paintId = global.stage.connect('after-paint', () => {
            this._frames++;
            this._painted = GLib.get_monotonic_time();
            this._timer ||= GLib.timeout_add(GLib.PRIORITY_DEFAULT, STILL_MS, () => this._still());
            // with none held, a probe at a frame every PROBE_MS: GJS's timer, once it has run, is set again by the next
            // object let go
            if (this._painted - this._probed >= PROBE_MS * 1000 && !this._holding()) {
                this._probed = this._painted;
                this._probe();
            }
        });
        this._probe();
    }

    _still() {
        const wait = this._painted / 1000 + STILL_MS - GLib.get_monotonic_time() / 1000;
        if (wait > 0) {
            this._timer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, Math.ceil(wait), () => this._still());
            return GLib.SOURCE_REMOVE;
        }
        this._timer = 0;
        if (this._holding())
            this._collect();
        else
            this._probe();
        return GLib.SOURCE_REMOVE;
    }

    _holding() {
        if (this._held?.is_destroyed())
            this._held = null;
        return this._held !== null;
    }

    // GJS's timer put off, and the heap collected now if enough was drawn since the last time and the screen is still
    _collect() {
        this._held.set_ready_time(GLib.get_monotonic_time() + LATEST_MS * 1000);
        if (this._frames >= FEW_FRAMES && GLib.get_monotonic_time() - this._painted >= STILL_MS * 1000) {
            this._frames = 0;
            System.gc();
        }
    }

    // an object let go, so that GJS sets its timer if none is set; the probe's ids looked up LOOK_MS later
    _probe() {
        if (this._look)
            return;
        const ids = probe();
        if (ids.length === 0)
            return;
        this._look = GLib.timeout_add(GLib.PRIORITY_DEFAULT, LOOK_MS, () => {
            this._look = 0;
            if (!this._holding()) {
                const context = GLib.MainContext.default();
                this._held = ids.map(id => context.find_source_by_id(id))
                    .find(source => source?.get_name()?.startsWith(NAME)) ?? null;
                if (this._held)
                    this._collect();
            }
            return GLib.SOURCE_REMOVE;
        });
    }

    destroy() {
        global.stage.disconnect(this._paintId);
        for (const id of [this._timer, this._look]) {
            if (id)
                GLib.source_remove(id);
        }
        this._timer = this._look = 0;
        if (this._holding())
            this._held.set_ready_time(0);
        this._held = null;
    }
}

// The mobile shell paints a window that closes into a picture of the window's size (windowManager.js, _destroyWindow:
// window._content), for a 230 ms fade when the window's workspace goes with it, and never lets go of it: the picture
// stays as long as anything knows the window. One is 10 MB of graphics memory on a Galaxy S10e, which no process's own
// memory shows: after fifteen apps opened and closed from a fresh start six were held and the shell had 189 MB of it,
// against 87 MB without them (2026-12-31). So it is let go once the fade is over, and the next collection frees it.
const FADE_OVER_MS = 1000;

export class LetGoOfClosedWindows {
    constructor() {
        this._timers = new Set();
        global.display.connectObject('window-created', (_display, window) => this._watch(window), this);
        for (const actor of global.get_window_actors())
            this._watch(actor.meta_window);
    }

    _watch(window) {
        window.connectObject('unmanaged', () => {
            const id = GLib.timeout_add(GLib.PRIORITY_LOW, FADE_OVER_MS, () => {
                this._timers.delete(id);
                delete window._content;
                return GLib.SOURCE_REMOVE;
            });
            this._timers.add(id);
        }, this);
    }

    destroy() {
        global.display.disconnectObject(this);
        for (const actor of global.get_window_actors())
            actor.meta_window.disconnectObject(this);
        for (const id of this._timers)
            GLib.source_remove(id);
        this._timers.clear();
    }
}

// the ids of the sources made, by this thread or another, while an object is let go here: GJS's timer among them when
// none was set; none when more than AT_MOST were made
const probeList = new Gio.ListStore();
function probe() {
    const before = newestSourceId();
    const dropped = new Gio.SimpleAction({name: 'dropped'});
    dropped.fromJS = true;      // GJS follows the references only of an object that has something of JS's on it
    probeList.append(dropped);
    probeList.remove(0);
    const made = newestSourceId() - before - 1;
    return made >= 1 && made <= AT_MOST ? Array.from({length: made}, (_, i) => before + 1 + i) : [];
}

// the newest source id: a source's, made and dropped at once
function newestSourceId() {
    const id = GLib.idle_add(GLib.PRIORITY_LOW, () => GLib.SOURCE_REMOVE);
    GLib.source_remove(id);
    return id;
}
