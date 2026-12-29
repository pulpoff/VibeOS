// lazycalendar.js against a stand-in of the date menu's calendar (ui/calendar.js): sources of events changed while it
// is hidden build nothing; shown, it is built once, with the newest source; while shown it builds as GNOME's does;
// undone, it is GNOME's again, and up to date. lazy-calendar.sh runs it.
import System from 'system';

import {buildWhenShown} from './lazycalendar.js';

// as ui/calendar.js: a new source rebuilds and updates; the source's 'changed' does so again; _update() rebuilds by
// itself on a new day
class Calendar {
    constructor() {
        this.mapped = false;
        this.built = [];
        this.updates = 0;
        this.newDay = false;
        this._handlers = new Map();
        this._next = 1;
    }

    connect(signal, handler) {
        this._handlers.set(this._next, [signal, handler]);
        return this._next++;
    }

    disconnect(id) {
        this._handlers.delete(id);
    }

    show(mapped) {
        this.mapped = mapped;
        for (const [signal, handler] of [...this._handlers.values()]) {
            if (signal === 'notify::mapped')
                handler();
        }
    }

    setEventSource(source) {
        this._source = source;
        source.changed = () => {
            this._rebuildCalendar();
            this._update();
        };
        this._rebuildCalendar();
        this._update();
    }

    _rebuildCalendar() {
        this.built.push(this._source.name);
        this.newDay = false;
    }

    _update() {
        this.updates++;
        if (this.newDay)
            this._rebuildCalendar();
    }
}

let failed = 0;
const check = (what, got, want) => {
    const ok = JSON.stringify(got) === JSON.stringify(want);
    print(`${ok ? 'ok  ' : 'FAIL'} ${what}${ok ? '' : `: ${JSON.stringify(got)}, not ${JSON.stringify(want)}`}`);
    failed += ok ? 0 : 1;
};
const source = name => ({name});

const calendar = new Calendar();
const undo = buildWhenShown(calendar);
const [locked, unlocked] = [source('locked'), source('unlocked')];
calendar.show(true);
check('shown with nothing new: not built', calendar.built, []);
calendar.show(false);
calendar.setEventSource(locked);
calendar.setEventSource(unlocked);
unlocked.changed();
check('locked, unlocked and the events in, hidden: not built', [calendar.built, calendar.updates], [[], 0]);
calendar.show(true);
check('shown: built once, with the newest source', [calendar.built, calendar.updates], [['unlocked'], 1]);
unlocked.changed();
check('events while shown: built at once', calendar.built, ['unlocked', 'unlocked']);
calendar.newDay = true;
calendar._update();
check('a new day while shown: built by the update', calendar.built.length, 3);
calendar.show(false);
calendar.show(true);
check('hidden and shown with nothing new: not built again', calendar.built.length, 3);
calendar.show(false);
calendar.setEventSource(locked);
undo();
check('undone while out of date: built', [calendar.built.length, calendar.built.at(-1)], [4, 'locked']);
calendar.setEventSource(unlocked);
check('undone: hidden, it builds as GNOME\'s does', calendar.built.length, 5);
check('undone: nothing left on it', [Object.hasOwn(calendar, '_rebuildCalendar'), Object.hasOwn(calendar, '_update'),
    calendar._handlers.size], [false, false, 0]);
System.exit(failed ? 1 : 0);
