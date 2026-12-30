// collect-when-still.js: gc.js with a stand-in stage, while D-Bus calls are made all the time (their timeouts are freed
// by another thread, so that no source but GJS's timer may be looked at): the heap is collected in still moments only,
// and GJS's own timer waits. Under an emulator (VIBEOS_TEST_EMULATED=1: the package build under qemu-user) the calls
// starve GJS's low-priority timer, which stays set under an id gc.js cannot know, so when the heap is collected is not
// checked there (the four checks of when, skipped and named); the sources looked at and the calls still are.
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import System from 'system';

const painted = [];
globalThis.global = {stage: {connect: (_name, f) => painted.push(f), disconnect: () => painted.pop()}};
const {CollectWhenStill} = await import('./gc.js');

const now = () => GLib.get_monotonic_time() / 1000;
const pause = ms => new Promise(done => GLib.timeout_add(GLib.PRIORITY_DEFAULT, ms, () => {
    done();
    return GLib.SOURCE_REMOVE;
}));
// a collection is told of with the next promise's job
const rest = async ms => {
    for (const end = now() + ms; now() < end;)
        await pause(15);
};
let failed = 0;
const check = (what, ok, more = '') => {
    print(`${ok ? 'ok' : 'NOT OK'} - ${what} ${more}`);
    failed += ok ? 0 : 1;
};
const EMULATED = GLib.getenv('VIBEOS_TEST_EMULATED') === '1';
// when the heap is collected: not under an emulator, whose D-Bus calls starve GJS's low-priority timer
const when = (what, ok, more = '') => EMULATED
    ? print(`skip - ${what} (VIBEOS_TEST_EMULATED=1: the emulator starves GJS's low-priority timer) ${more}`)
    : check(what, ok, more);

let looked = 0, others = 0;
const find = GLib.MainContext.prototype.find_source_by_id;
GLib.MainContext.prototype.find_source_by_id = function (id) {
    const source = find.call(this, id);
    looked++;
    others += source && !source.get_name()?.startsWith('[gjs] Garbage Collection') ? 1 : 0;
    return source;
};

let collected = [];
const registry = new FinalizationRegistry(() => {
    collected.push(now());
    registry.register({}, 0);
});
registry.register({}, 0);

let calls = 0, calling = true;
const bus = Gio.bus_get_sync(Gio.BusType.SESSION, null);
function call() {
    bus.call('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'GetId', null, null,
        Gio.DBusCallFlags.NONE, 25000, null, () => {
            calls++;
            if (calling)
                call();
        });
}

// frames for `ms`, 8 ms apart, and what is let go meanwhile
async function draw(ms) {
    for (const end = now() + ms; now() < end;) {
        painted.forEach(f => f());
        const list = new Gio.ListStore(), o = new Gio.SimpleAction({name: 'x'});
        o.fromJS = true;
        list.append(o);
        list.remove(0);
        await pause(8);
    }
}

async function run() {
    const gc = new CollectWhenStill();
    for (let i = 0; i < 40; i++)
        call();
    // GJS's timer of the start runs once, then the next is held
    await draw(10800);
    await rest(700);

    collected = [];
    let start = now();
    await draw(11500);
    when('none while drawing, for longer than GJS waits', collected.length === 0,
        collected.map(t => Math.round(t - start)).join(' '));
    start = now();
    await rest(900);
    when('one in the still moment after', collected.length === 1 && collected[0] - start > 200,
        collected.map(t => Math.round(t - start)).join(' '));

    collected = [];
    for (let i = 0; i < 6; i++) {
        await draw(200);
        await rest(450);
    }
    when('one after each gesture', collected.length === 6, collected.length);

    collected = [];
    painted.forEach(f => f());
    await rest(700);
    check('none for a frame or two', collected.length === 0, collected.length);

    gc.destroy();
    await rest(300);
    when('GJS\'s timer runs again once this ends', collected.length === 1 && painted.length === 0, collected.length);
    calling = false;
    check('no source but GJS\'s timer was looked at', looked > 0 && others === 0, `${others} of ${looked}`);
    check('D-Bus calls were made throughout', calls > 1000, calls);
}

try {
    await run();
} catch (e) {
    logError(e);
    failed++;
}
System.exit(failed ? 1 : 0);
