// The power menu's items and what they ask of logind (powermenu.js; power-menu.sh runs this on a copy with
// stand-ins, its restarts.js reading DIR/etc/android and DIR/etc/recovery): Restart to recovery only with its file and
// never over the lock screen; its question first, nothing asked of logind before Restart; Cancel asking nothing;
// Restart asking for the recovery's reboot parameter, then the restart, under the end cover; the plain Restart's and
// Android's parameters as before.
import GLib from 'gi://GLib';
import System from 'system';

import {Keyguard, state} from './stand-ins.js';
import {PowerMenu} from './powermenu.js';

const dir = ARGV[0];
let failed = 0;

function check(ok, what) {
    print(`${ok ? 'ok' : 'not ok'} - ${what}`);
    if (!ok)
        failed++;
}

function same(a, b, what) {
    const ok = JSON.stringify(a) === JSON.stringify(b);
    check(ok, ok ? what : `${what}: ${JSON.stringify(a)}, not ${JSON.stringify(b)}`);
}

const ANDROID = GLib.build_filenamev([dir, 'etc', 'android']);
const RECOVERY = GLib.build_filenamev([dir, 'etc', 'recovery']);
function conf(path, text) {
    if (text === null)
        GLib.unlink(path);
    else
        GLib.file_set_contents(path, text);
}
conf(ANDROID, '');
conf(RECOVERY, '');
conf(ANDROID, null);
conf(RECOVERY, null);

let secure = false, lockdowns = 0;
const keyguard = new Keyguard();
const menu = new PowerMenu({secure: () => secure, lockdown: () => lockdowns++, keyguard});

// the open menu's buttons: [label, icon, x, y] each, in order
function buttons() {
    return menu._panel.children.map(b => {
        const box = b.children[0];
        const icon = box.children.find(c => c.size !== undefined);
        return [b.accessible_name, icon?.name ?? null, b.x, b.y];
    });
}
const labels = () => buttons().map(b => b[0]);
function button(label) {
    return menu._panel.children.find(b => b.accessible_name === label);
}
function reset() {
    state.calls.length = 0;
    state.covers.length = 0;
    state.dialogs.length = 0;
    state.helpers.length = 0;
}
const flush = () => new Promise(resolve => GLib.idle_add(GLib.PRIORITY_DEFAULT, () => {
    resolve();
    return GLib.SOURCE_REMOVE;
}));

// ---- which items

menu.open();
same(labels(), ['Power off', 'Restart'], 'no files: Power off and Restart');
menu.closeNow();

conf(RECOVERY, 'reboot=recovery\n');
menu.open();
same(labels(), ['Power off', 'Restart', 'Restart to recovery'], 'with /etc/vibeos/recovery: Restart to recovery, last');
same(buttons()[2][1], 'ic_lock_restart_recovery', "its icon: LineageOS's ic_lock_restart_recovery");
// (reference px: a panel 72 + 2 * (288 + 72) wide, a button 288, at a third of them each here)
const [, , , y0] = buttons()[0], [, , x2, y2] = buttons()[2];
check(y2 > y0 && x2 === (792 - 288) / 2 / 3, 'alone in a row of its own, in the middle');
menu.closeNow();

keyguard.set(true);
menu.open();
same(labels(), ['Power off', 'Restart'], 'over the lock screen: no Restart to recovery');
menu.closeNow();
secure = true;
menu.open();
same(labels(), ['Lockdown', 'Power off', 'Restart'], 'over a secure lock screen: no Restart to recovery either');
menu.closeNow();
keyguard.set(false);

conf(ANDROID, 'reboot=android\n');
menu.open();
same(labels(), ['Lockdown', 'Power off', 'Android', 'Restart', 'Restart to recovery'],
    'a PIN, an Android and a recovery: all five, in that order');
same(new Set(buttons().map(b => b[3])).size, 3, 'in three rows');
menu.closeNow();

conf(RECOVERY, `reboot=recovery\nunless=${ANDROID}\n`);
menu.open();
same(labels(), ['Lockdown', 'Power off', 'Android', 'Restart'],
    "the S10e's dual boot (unless= its Android file): no Restart to recovery");
menu.closeNow();
conf(ANDROID, null);
secure = false;
menu.open();
same(labels(), ['Power off', 'Restart', 'Restart to recovery'], "the S10e's one-zip install (no Android file): the item");

// ---- Restart to recovery: the question, then the restart

reset();
button('Restart to recovery').emit('clicked');
check(!menu.layer.visible && state.modal.length === 0, 'tapped: the menu goes, its grab let go');
same(state.dialogs.length, 1, 'one question');
const q = state.dialogs[0];
same(q.question, {kind: 'recovery', name: 'TWRP'}, "the recovery's question, the recovery named TWRP (none in the file)");
check(q.shown, 'shown');
same(state.calls, [], 'nothing asked of logind yet');
same(state.covers.length, 0, 'no cover yet');

q.answer(null);
await flush();
same(state.calls, [], 'Cancel: nothing asked of logind');
same(state.covers.length, 0, 'Cancel: no cover');
check(menu._question === null, 'Cancel: the question gone');

menu.open();
button('Restart to recovery').emit('clicked');
const q2 = state.dialogs[1];
q2.answer('yes');
same(state.covers.length, 1, 'Restart: the end cover up, with the restart to ask');
same(state.calls, [], 'Restart: logind asked only once the cover is up (the cover asks)');
await state.covers[0]();
same(state.calls, [
    ['org.freedesktop.login1.Manager', 'SetRebootParameter', ['recovery']],
    ['org.freedesktop.login1.Manager', 'Reboot', [false]],
], "the cover's ask: logind's reboot parameter recovery, then Reboot (no interactive question)");
check(menu._question === null, 'Restart: the question gone');

// a name from the file
reset();
conf(RECOVERY, 'reboot=recovery\nname=LineageOS Recovery\n');
menu._cover.showing = false;
menu.open();
button('Restart to recovery').emit('clicked');
same(state.dialogs[0].question, {kind: 'recovery', name: 'LineageOS Recovery'}, "the file's name in the question");

// the menu again over the question: the question goes, unanswered
menu.open();
check(state.dialogs[0].closed, 'the menu opened again: its question closed');
same(state.covers.length, 0, '... and nothing restarted');
menu.closeNow();

// logind says no: the ask throws, so the cover goes (endcover.js)
reset();
menu.open();
button('Restart to recovery').emit('clicked');
state.dialogs[0].answer('yes');
state.refuse = true;
let threw = false;
try {
    await state.covers[0]();
} catch {
    threw = true;
}
check(threw, "logind's no (SetRebootParameter refused): the ask throws, for the cover to go");
same(state.calls.map(c => c[1]), ['SetRebootParameter'], '... and no Reboot after it');
menu._cover.showing = false;

// the phone locking with the question up: the question goes, unanswered
reset();
menu.open();
button('Restart to recovery').emit('clicked');
keyguard.set(true);
check(state.dialogs[0].closed, 'the lock screen came up: its question closed');
same(state.covers.length, 0, '... and nothing restarted');
keyguard.set(false);

// a helper instead of a mode
reset();
conf(RECOVERY, 'helper=/usr/local/sbin/x-boot-recovery\n');
menu.open();
button('Restart to recovery').emit('clicked');
state.dialogs[0].answer('yes');
await state.covers[0]();
same(state.helpers, [['pkexec', '/usr/local/sbin/x-boot-recovery']], 'helper=: run through pkexec');
same(state.calls, [], '... logind not asked');
menu._cover.showing = false;

// ---- the others, as before

reset();
conf(ANDROID, 'reboot=android\n');
menu.open();
button('Restart').emit('clicked');
same(state.dialogs.length, 0, 'Restart: no question');
await state.covers[0]();
same(state.calls.map(c => [c[1], c[2]]), [['SetRebootParameter', ['']], ['Reboot', [false]]],
    'Restart: the reboot parameter cleared, then Reboot');
menu._cover.showing = false;

reset();
menu.open();
button('Android').emit('clicked');
await state.covers[0]();
same(state.calls.map(c => [c[1], c[2]]), [['SetRebootParameter', ['android']], ['Reboot', [false]]],
    'Android: its reboot parameter, then Reboot');
menu._cover.showing = false;

reset();
menu.open();
button('Power off').emit('clicked');
await state.covers[0]();
same(state.calls.map(c => [c[1], c[2]]), [['PowerOff', [false]]], 'Power off: PowerOff, no reboot parameter');
menu._cover.showing = false;

// ---- taken down with a question up

reset();
conf(ANDROID, null);
menu.open();
button('Restart to recovery').emit('clicked');
menu.destroy();
check(state.dialogs[0].closed, 'the extension turned off: the question gone');
same(state.covers.length, 0, '... nothing restarted');
same(keyguard.connections, 0, "... and the keyguard's signal let go");

print(failed ? `# ${failed} failed` : '# all passed');
System.exit(failed ? 1 : 0);
