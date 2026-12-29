// GJS collects the whole JS heap, in one piece, 10 s after any object made in JS loses its last other reference: an
// actor destroyed, an ease finished, which is nearly every gesture. Here that is a 25-30 ms stop of the shell, and it
// fell in whatever animation ran 10 s later: the next gesture's, a third of the time (2026-11-04). So GJS's timer is
// held off, and the heap is collected once the screen has been still for a moment after drawing.
//
// GJS sets one timer at a time and keeps its id to itself. With none set, letting an object go here sets one, whose id
// is then the one between two others made just before and after. The main context's sources must not be gone through
// for it: the timeout of a D-Bus call is freed by GDBus's own thread as the reply comes in, and a source found by its
// id at that moment is freed twice, which crashed the shell at a later collection (2026-12-29).
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import System from 'system';

const STILL_MS = 300;
const FEW_FRAMES = 8;           // drawn since the last collection: the clock's minute is no gesture
const LATEST_MS = 120000;       // GJS's timer runs this long after the last still moment, whatever is drawn
const NAME = '[gjs] Garbage Collection';

export class CollectWhenStill {
    constructor() {
        this._held = null;
        this._frames = 0;
        this._painted = 0;
        this._timer = 0;
        this._paintId = global.stage.connect('after-paint', () => {
            this._frames++;
            this._painted = GLib.get_monotonic_time();
            this._timer ||= GLib.timeout_add(GLib.PRIORITY_DEFAULT, STILL_MS, () => this._still());
        });
    }

    _still() {
        const wait = this._painted / 1000 + STILL_MS - GLib.get_monotonic_time() / 1000;
        if (wait > 0) {
            this._timer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, Math.ceil(wait), () => this._still());
            return GLib.SOURCE_REMOVE;
        }
        this._timer = 0;
        if (!this._held || this._held.is_destroyed())
            this._held = collectionTimer();
        if (this._held) {
            this._held.set_ready_time(GLib.get_monotonic_time() + LATEST_MS * 1000);
            if (this._frames >= FEW_FRAMES) {
                this._frames = 0;
                System.gc();
            }
        }
        return GLib.SOURCE_REMOVE;
    }

    destroy() {
        global.stage.disconnect(this._paintId);
        if (this._timer)
            GLib.source_remove(this._timer);
        this._timer = 0;
        if (this._held && !this._held.is_destroyed())
            this._held.set_ready_time(0);
        this._held = null;
    }
}

// GJS's timer, set here; null while one is set already, which runs within 10 s
function collectionTimer() {
    const before = newestSourceId();
    const list = new Gio.ListStore();
    const dropped = new Gio.SimpleAction({name: 'dropped'});
    dropped.fromJS = true;      // GJS follows the references only of an object that has something of JS's on it
    list.append(dropped);
    list.remove(0);
    if (newestSourceId() !== before + 2)
        return null;
    const source = GLib.MainContext.default().find_source_by_id(before + 1);
    return source?.get_name()?.startsWith(NAME) ? source : null;
}

// the newest source id: a source's, made and dropped at once
function newestSourceId() {
    const id = GLib.idle_add(GLib.PRIORITY_LOW, () => GLib.SOURCE_REMOVE);
    GLib.source_remove(id);
    return id;
}
