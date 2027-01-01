# gjs 1.90.1: garbage collected in slices

GJS collects the shell's whole JS heap ten seconds after any object made in JS loses its last other reference, which is
nearly every gesture, and in one piece. The desktop stands still for that long: no picture, no touch, no word to an app
that it may draw. While something moves that comes every ten seconds.

`extension/gc.js` keeps GJS's timer back and collects while the screen is still. It can only do so when it set that timer
itself, and when something else lets go of an object first it can't: during a long gesture, or one right after the other,
the timer runs as if nobody held it.

| Patch | What it does |
| --- | --- |
| `0001-context-collect-garbage-in-slices-from-the-ten-second-timer.patch` | the timer starts an incremental collection, and an idle source goes on with it 3 ms at a time |

It belongs in GJS itself: every GNOME Shell stops like this, a phone's only longer. It has not been offered there yet.

## Measured

A Galaxy S10e (Exynos 9820, 60 Hz), 2026-12-31, VibeOS 1:0.3.2+2, slow drags in Settings one after the other, each of
1.6 s; a pause is an app without a new picture for more than 80 ms while the finger moves. The engine's own report
(`JS_GC_PROFILE`) says how long it stood still for:

| | gjs 1.90.1 | with the patch |
| --- | --- | --- |
| pauses, one drag of the 40 left out | 3 in 40 drags, 6 in 60 | 0 in 60 |
| the timer's collection, longest piece | 42 to 70 ms (16 of them) | 5 to 11 ms (13), in two shorter runs up to 16 ms |
| JS heap at that time | 10.2 to 10.3 MB | 10.2 to 10.3 MB |

The drag left out had three pauses, of 120 to 314 ms, while the shell drew 238 pictures of its own; what that was is not known.

`test/stops.js SECONDS` runs in gjs alone: 9000 objects kept, 360 a second made and let go, each with a signal that has
to arrive. The longest stop was 101 to 137 ms, and 20 to 35 ms with the patch. What is left there is one step the engine
does not divide, signing off the wrappers of dead objects, 3600 at a time in this test.

Collections in one piece remain for System.gc(), as `extension/gc.js` calls it at still moments, and for low memory.

## When Debian's GJS moves

The archive's pin (`archive/vibeos-builds.pref`) keeps GJS at 500, as WebKitGTK: a phone takes Debian's newer GJS at
once, its security and ABI fixes with it, and loses this patch until the next build. So at each release check
Debian's gjs against the archive's (`archive/check-builds-pin.sh` says when Debian's is newer) and, if it moved,
rebuild `+vibeosN` on Debian's new version with this patch (it must still apply: `patch --dry-run`), GJS's own tests
and stops.js, the extension's suite and its whole-shell tests on the mobile shell with it.
