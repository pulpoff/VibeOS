// closed-windows.js: gc.js's LetGoOfClosedWindows with stand-in windows: a closed window keeps the picture the shell
// made of it while its fade runs and has none a second later; a window that is open keeps what it has; nothing is left
// connected or waiting once it is destroyed.
import GLib from 'gi://GLib';
import System from 'system';

// the shell's connectObject and disconnectObject, as far as gc.js uses them
class Signals {
    handlers = [];
    connectObject(name, f, owner) {
        this.handlers.push({name, f, owner});
    }

    disconnectObject(owner) {
        this.handlers = this.handlers.filter(h => h.owner !== owner);
    }

    emit(name, ...args) {
        for (const h of this.handlers.filter(o => o.name === name))
            h.f(this, ...args);
    }
}

const display = new Signals(), open = [];
globalThis.global = {display, get_window_actors: () => open.map(meta_window => ({meta_window}))};
const {LetGoOfClosedWindows} = await import('./gc.js');

const pause = ms => new Promise(done => GLib.timeout_add(GLib.PRIORITY_DEFAULT, ms, () => {
    done();
    return GLib.SOURCE_REMOVE;
}));
let failed = 0;
const check = (what, ok) => {
    print(`${ok ? 'ok' : 'NOT OK'} - ${what}`);
    failed += ok ? 0 : 1;
};
function close(window) {
    open.splice(open.indexOf(window), 1);
    window._content = {picture: true};
    window.emit('unmanaged');
}

const early = new Signals(), kept = new Signals();
open.push(early, kept);
const letGo = new LetGoOfClosedWindows();
const late = new Signals();
open.push(late);
display.emit('window-created', late);
kept._content = {picture: true};

close(early);
close(late);
await pause(400);
check('the pictures are there while the fade runs', !!early._content && !!late._content);
await pause(900);
check('a window there before has let go of its picture', !('_content' in early));
check('a window opened since has let go of its picture', !('_content' in late));
check('an open window keeps its own', !!kept._content);

const last = new Signals();
open.push(last);
display.emit('window-created', last);
close(last);
letGo.destroy();
await pause(1200);
check('destroyed: nothing waits any more', !!last._content);
check('destroyed: nothing is connected', display.handlers.length === 0 && kept.handlers.length === 0);
System.exit(failed ? 1 : 0);
