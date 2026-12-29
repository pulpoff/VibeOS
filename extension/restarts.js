// The power menu's restarts besides the plain one (powermenu.js), as the device package writes them: a file each in
// /etc/vibeos, of key=value lines (any other line is let be):
//   android    the restart into the Android this phone dual-boots with (its Android item)
//   recovery   the restart into its recovery, TWRP or LineageOS Recovery (Restart to recovery)
// The keys:
//   reboot=<mode>    logind's restart with this reboot parameter, the kernel's reboot mode ("android" on the Galaxy
//                    S10e's dual boot; "recovery" for the recovery, which the device tree's reboot-mode turns into
//                    S-Boot's INFORM3 magic on the Galaxys, or into the PMIC's PON reason on the POCO)
//   helper=<path>    a program run through pkexec instead, for a device that also has to set the bootloader message in
//                    misc (the Tab S5e, the Xiaomi Pad 5); its polkit action lets the active session run it
//   name=<words>     what the restart's confirmation calls the recovery ("TWRP" where none is named)
//   unless=<path>    no item where <path> is there: the S10e's recovery item, whose RECOVERY holds U-Boot (VibeOS
//                    itself) on the dual-boot install, which alone has /etc/vibeos/android
// A file that is not there, or that names neither a mode nor a helper, gives no item.
import GLib from 'gi://GLib';

export const ANDROID_CONF = '/etc/vibeos/android';
export const RECOVERY_CONF = '/etc/vibeos/recovery';

// {reboot} or {helper}, with {name}, from the file at @path; null for no item
export function readRestart(path) {
    let text;
    try {
        text = new TextDecoder().decode(GLib.file_get_contents(path)[1]);
    } catch {
        return null;
    }
    const keys = {};
    for (const line of text.split('\n')) {
        const m = line.match(/^\s*(reboot|helper|unless)\s*=\s*(\S+)\s*$/) ??
            line.match(/^\s*(name)\s*=\s*(\S(?:.*\S)?)\s*$/);
        if (m)
            keys[m[1]] = m[2];
    }
    if (keys.unless?.startsWith('/') && GLib.file_test(keys.unless, GLib.FileTest.EXISTS))
        return null;
    const name = keys.name ?? null;
    if (keys.helper)
        return {helper: keys.helper, name};
    return keys.reboot ? {reboot: keys.reboot, name} : null;
}
