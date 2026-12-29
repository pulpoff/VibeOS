// The power menu's own restarts (restarts.js; power-restarts.sh runs this on a copy): what the device package's lines
// in /etc/vibeos/android and /etc/vibeos/recovery give, and what build-device.sh writes for each device, where the
// runner found it (DIR/devices/DEVICE/etc/vibeos/recovery).
import GLib from 'gi://GLib';
import System from 'system';

import {ANDROID_CONF, RECOVERY_CONF, readRestart} from './restarts.js';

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

let n = 0;
function file(text) {
    const path = GLib.build_filenamev([dir, `conf-${n++}`]);
    GLib.file_set_contents(path, text);
    return path;
}
const here = file('');          // a path that is there, for unless=
const gone = GLib.build_filenamev([dir, 'not-there']);

same([ANDROID_CONF, RECOVERY_CONF], ['/etc/vibeos/android', '/etc/vibeos/recovery'], 'the two files the menu reads');

// ---- the lines

same(readRestart(gone), null, 'no file: no item');
same(readRestart(file('')), null, 'an empty file: no item');
same(readRestart(file('# reboot=recovery\nname=TWRP\n')), null, 'neither a mode nor a helper (a comment is no line): no item');
same(readRestart(file('reboot=android\n')), {reboot: 'android', name: null}, "the S10e's Android: logind's restart, mode android");
same(readRestart(file('reboot=recovery\n')), {reboot: 'recovery', name: null}, "a recovery restart, no name: the menu's own");
same(readRestart(file('  reboot = recovery  \n')), {reboot: 'recovery', name: null}, 'spaces around the key and value');
same(readRestart(file('reboot=recovery\r\n')), {reboot: 'recovery', name: null}, 'a line ending in CR LF');
same(readRestart(file('reboot=two words\n')), null, 'a mode with a space in it is no mode');
same(readRestart(file('helper=/usr/local/sbin/x-boot-android\nreboot=android\n')),
    {helper: '/usr/local/sbin/x-boot-android', name: null}, 'a helper over a mode (pkexec)');
same(readRestart(file('reboot=recovery\nname=LineageOS Recovery\n')), {reboot: 'recovery', name: 'LineageOS Recovery'},
    'a name of more than one word, kept whole');
same(readRestart(file('reboot=recovery\nname=  TWRP 3.7  \n')), {reboot: 'recovery', name: 'TWRP 3.7'},
    "a name's spaces around it dropped");
same(readRestart(file('reboot=recovery\nname=\n')), {reboot: 'recovery', name: null}, 'an empty name is none');
same(readRestart(file(`reboot=recovery\nunless=${here}\n`)), null, 'unless= a path that is there: no item');
same(readRestart(file(`reboot=recovery\nunless=${gone}\n`)), {reboot: 'recovery', name: null},
    'unless= a path that is not there: the item');
same(readRestart(file('reboot=recovery\nunless=conf-0\n')), {reboot: 'recovery', name: null},
    'unless= a relative path is no condition');
same(readRestart(file('reboot=android\nreboot=recovery\n')), {reboot: 'recovery', name: null}, 'the last line of a key counts');
same(readRestart(file('Reboot=recovery\nREBOOT=recovery\nrebooting=recovery\n')), null, 'keys in lower case, whole');

// ---- build-device.sh's files: S-Boot's or ABL's recovery where the item is, none where it is not

const built = GLib.build_filenamev([dir, 'devices']);
if (GLib.file_test(built, GLib.FileTest.IS_DIR)) {
    const conf = d => GLib.build_filenamev([built, d, 'etc', 'vibeos', 'recovery']);
    const has = d => GLib.file_test(conf(d), GLib.FileTest.EXISTS);
    const lines = d => has(d) ? new TextDecoder().decode(GLib.file_get_contents(conf(d))[1]) : null;
    for (const d of ['s10e', 's20', 'poco', 'starlte'])
        check(has(d) && /^reboot=recovery$/m.test(lines(d)), `${d}: /etc/vibeos/recovery names reboot=recovery`);
    for (const d of ['s5e', 'nabu'])
        check(!has(d), `${d}: no /etc/vibeos/recovery (no item)`);
    if (has('s10e')) {
        // where the S10e's own unless= points: the dual boot's /etc/vibeos/android, the one-zip install's absence of it
        const s10e = lines('s10e');
        same(s10e.match(/^unless=(.*)$/m)?.[1], '/etc/vibeos/android', "s10e: no item where /etc/vibeos/android is");
        same(readRestart(file(s10e)), {reboot: 'recovery', name: null},
            "s10e, the one-zip install (no Android left): the item, TWRP in its confirmation");
        same(readRestart(file(s10e.replace('/etc/vibeos/android', here))), null,
            "s10e, the dual boot (U-Boot in RECOVERY, the Android file there): no item");
    }
    for (const d of ['s20', 'poco']) {
        if (has(d))
            same(readRestart(conf(d)), {reboot: 'recovery', name: 'LineageOS Recovery'}, `${d}: LineageOS Recovery`);
    }
    if (has('starlte'))
        same(readRestart(conf('starlte')), {reboot: 'recovery', name: null}, 'starlte: TWRP');
    for (const d of ['s10e', 's20', 'poco', 'starlte']) {
        if (has(d))
            check(!/0x1234567[1d]|download|bootloader/i.test(lines(d)), `${d}: no download or bootloader mode named`);
    }
} else {
    print('# no image/build-device.sh in this tree: its files not checked');
}

print(failed ? `# ${failed} failed` : '# all passed');
System.exit(failed ? 1 : 0);
