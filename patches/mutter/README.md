# mutter: 51.0-3+gp1 and the mobile shell's mutter-mobile 51.1.mobile.22

Thirteen patches to mutter 51, for a phone. The first five do nothing on a desktop; 0006 fixes a desktop's window too
(one maximized when it went fullscreen and the monitors changed before it came out), 0007 a crash any Wayland
client could cause on any mutter, 0008 a critical any Wayland client asking for fullscreen before its first
commit causes beside another window, and 0009 a crash 0005 brought in when an app closes its window. 0010 and 0011
save GPU time: 0010 on an Adreno only, 0011 only where the device asks for it. 0012 and 0013 keep what is under a
finger under it, each only where the device asks for it.

| Patch | What it does |
| --- | --- |
| `0001-clutter-blur-keep-the-blur-s-buffers-for-the-next-frame.patch` | clutter: the blur keeps its buffers for the next frame instead of making new ones for every frame it changes in |
| `0002-monitor-manager-let-the-compositor-keep-the-outputs-on.patch` | monitor manager: the compositor can keep the outputs on (`power-save-blocked`), for the always-on display |
| `0003-monitor-allow-a-phone-s-logical-size.patch` | monitor: a phone's logical size is allowed (a 1080x2280 panel at scale 3) |
| `0004-orientation-manager-export-the-tracking-inhibit.patch` | orientation manager: `meta_orientation_manager_inhibit_tracking()` and `_uninhibit_tracking()` exported (META_EXPORT) |
| `0005-window-actor-wayland-sync-again-when-a-surface-changes-size.patch` | window actor (Wayland): a fullscreen window syncs again when its surface changes size |
| `0006-window-a-maximized-window-leaving-fullscreen-fits-the-work-area-as-it-is-now.patch` | window: a maximized (or tiled) window leaving fullscreen is constrained, so it fits the work area as it is now, not as it was when it went fullscreen: the Video Player turned sideways (full screen) and upright again kept its landscape width on the portrait screen |
| `0007-wayland-a-toplevel-tag-for-a-toplevel-without-a-window-is-ignored.patch` | xdg-toplevel-tag (Wayland): a tag set on a toplevel that has no window just now (a modal dialog unmanaged with its parent) is ignored, as every xdg_toplevel request already does, instead of crashing the compositor and the session |
| `0008-window-a-window-not-shown-yet-is-not-raised-as-it-goes-fullscreen.patch` | window: a window not shown yet (a Wayland client asking for fullscreen before its first commit) is not raised as it goes fullscreen: it is in no stack yet (no `meta_window_set_stack_position_no_sync` critical). Not shipped: in no build yet, and none is made for it alone; it rides the next `/opt/gnome-mobile` build made for another reason, with that build's phone boot check |
| `0009-window-actor-wayland-don-t-sync-a-window-actor-that-is-torn-down.patch` | window actor (Wayland): 0005's sync is skipped once the window actor is destroyed; before, GNOME Shell crashed when an app closed its window (`image/test/mutter-close-test.sh`) |
| `0010-stage-impl-on-adreno-repair-the-bounding-box-instead-of-using-the-stencil.patch` | stage: on an Adreno (GL vendor `freedreno`) a partial redraw of several rectangles paints their bounding box with a scissor. The stencil clip made the GPU load and store every tile of that box |
| `0011-onscreen-native-an-8-bpc-buffer-for-a-panel-that-shows-no-more.patch` | onscreen (native): with `MUTTER_SCANOUT_8BPC=1` the screen's buffer is XRGB8888 before XRGB2101010, for a panel with 8 bits per color. Unset, nothing changes |
| `0012-touch-app-and-compositor-share-one-refresh-while-a-finger-is-down.patch` | frame clock, Wayland: with `MUTTER_TOUCH_ONE_REFRESH=1`, while a finger is down, an app's frame is drawn and shown within one refresh instead of three |
| `0013-seat-impl-show-a-finger-where-it-will-be-when-the-frame-is-on-the-panel.patch` | seat (native): with `MUTTER_TOUCH_PREDICT=1` a finger is shown where it will be when the frame drawn for it is on the panel. Needs 0012 |
| `0014-frame-clock-an-app-starts-as-late-as-its-frame-still-makes-the-refresh.patch` | frame clock, Wayland: while a finger is down an app starts drawing as late as its frame still makes the next refresh, with the newest report of the finger. Needs 0012 and 0013 |
| `0015-frame-clock-an-app-that-needs-more-than-a-refresh-starts-before-it.patch` | frame clock, Wayland: while a finger is down an app whose frame, with the desktop's, takes longer than a refresh is told to draw up to 3.5 ms before it. Needs 0012 to 0014 |

`series` lists them in order. The build scripts take `0*.patch` from this folder in name order, but for
`mobile-only`: 0012 to 0015 are for mutter-mobile alone (0012 and 0013 change `src/wayland/meta-wayland.c` where it
differs from Debian's 51.0-3, and 0014 and 0015 build on 0012), so `image/build-mutter.sh` leaves them out of Debian's
mutter and `image/test/mutter-close-test.sh` applies them to mutter-mobile only.

0006 to 0015 are in neither build below yet. The next `/opt/gnome-mobile` takes them as they are (0006 and
0008 apply 159 lines further down; 0007's file is the same in both mutters). A Debian mutter build with them needs a version after
51.0-3+gp1: [`image/build-mutter.sh`](../../image/build-mutter.sh) still names its build that, though its changelog
line now lists 0001-0011.

The phones' shell crashes for want of 0009. On 12-19 a Mi Pad 5 with 1:0.2.5 crashed (SIGSEGV at address 0x18)
as LibreOffice Writer closed, with the stack 0009 names: `meta_window_get_display` <- `surface_size_changed` <- ... <-
`meta_shaped_texture_set_texture` <- `meta_surface_actor_wayland_dispose` <- ... <- `surface_container_dispose`.
The shipped `surface_size_changed` (offset 0x1b9ce0 in its libmutter) asks for the display with no check, and the
crash's return address is the instruction after that call. On the desk, mutter-mobile with 0001-0008 under gdb
crashes the same way when a window that keeps its buffer is torn down: mousepad's (GTK 3) closed by the shell or its
client killed, and LibreOffice's first window as it starts. With 0009 none of them does. A surface with a
viewport destination size (GTK 4 sets one at a fractional scale) keeps its size as its buffer goes (`update_size`), so
the handler is not called for it.

Each build lists the patches it applied, one file name a line, beside its library: `/opt/gnome-mobile/share/vibeos/mutter-patches`
([`image/build-mobile.sh`](../../image/build-mobile.sh)) and `/usr/share/vibeos/mutter-patches` in `libmutter-51-0`
([`image/build-mutter.sh`](../../image/build-mutter.sh)), both from the build's own record of what applied
([`image/mutter-patches-marker.sh`](../../image/mutter-patches-marker.sh); `image/test/mutter-patches-marker-test.sh`
checks it on the desk). The shell's extension follows Android apps' orientation tags only when the list beside the
libmutter it runs on has 0007: a mutter without 0007 is crashed by a tag on a toplevel without a window, and the two
builds below have no list, so they have no tags.

## What 0012 and 0013 do

A POCO X3 NFC (Adreno 618, 120 Hz, touchscreen at 240 reports a second), 2026-12-31. Finger to panel is the time from
the newest report an app could use to the refresh its frame is shown at, traced through the kernel for every refresh of
a slow drag in Settings; the touchscreen's own delay before it reports is not in it:

| | before | with 0012 and 0013 |
| --- | --- | --- |
| finger to panel, four drags each | 23.6 to 25.4 ms | 9.2 to 10.7 ms |
| the same frame shown twice, of about 325 refreshes | 2 to 6 | 0 |
| page behind the finger, slow reading stroke | 20 to 24 px | 1.3 to 3.3 px |
| page behind the finger, to and fro twice a second | 47 to 52 px | 8 to 11 px |
| page behind the finger, strokes as people make them | 18 to 28 px | 8 to 12 px |
| fling in an app | 116 to 120 frames/s | 114 to 119 |

What it costs: a finger that stops dead is passed for a moment. In the traces that was 20 px from 1500 px/s, and up to 50
from 3800 px/s to nothing within one report, which a script can do and a hand cannot; the page is back under the finger
80 ms later. At two turns a second it stays within some 14 px, with single frames at 35 as it sets off again. Closing the app drawer and going home lose up to about 5 frames a second of 117.
One drag of 13 with this design (none of the four with the patches as they are here) stayed at two refreshes, 20 ms.

The Browser is left out (`MUTTER_TOUCH_ONE_REFRESH_NOT`). Its page is drawn by another process, some 4 ms after its
window's frame began, and a window that had nothing to show is not drawn again for a whole refresh: of about 347
refreshes of a slow drag 119 to 171 showed nothing new, with it left out 25 to 77. Followed picture by picture, a page is
on the panel 23 to 27 ms after the finger's report then, as before these patches (25 to 35). Any other app whose picture
is made by a second process should be looked at the same way before it is trusted here; Android's Settings in Waydroid
kept 311 to 342 of about 350.

## What 0014 does

A Galaxy S10e (Mali-G76, 60 Hz), 2026-12-31: slow drags in Settings, three rounds of a drag after each start of the
desktop, the two versions by turns, and seven more with 0014 at the end. The first drag after a start is slower in both
and left out here:

| | before | with 0012 and 0013 | with 0014 as well |
| --- | --- | --- | --- |
| finger to panel | 28 to 34 ms | 19.7 to 21.8 ms | 13.6 to 16.7 ms |
| of it the finished frame waiting for the panel | | 8.8 to 9.0 ms | 3.5 to 5.1 ms |

A refresh is 16.7 ms there. One drag of 11 with 0014 showed the same frame twice 15 times in 141 refreshes; it did not
happen again in the seven after it. A POCO X3 NFC has run it as well, but not in turns with the version before.

## What 0015 does

The Browser on a POCO X3 NFC (120 Hz): page, window and desktop take some 9 ms one after the other, and a refresh has
8.3. The compositor has handed its last frame over 2 ms before the refresh, so the next one may begin there. Slow drags
on a long page, each picture followed from the finger's report to the panel, 2026-12-31, starts of the Browser and of
the desktop mixed, 12 and 18 drags:

| | left out of 0012 (`..._NOT=vibeos.Browser`) | with 0015 | with 0015 and patches/gtk4 0002 |
| --- | --- | --- | --- |
| finger to panel, median | 26.9 ms | 17.4 ms | 11.0 ms |
| lowest and highest | 22.8 to 35.1 ms | 16.6 to 19.3 ms | 9.2 to 16.4 ms |
| refreshes with nothing new, of about 348 | 31 (2 to 82) | 24 (10 to 39) | 25 (3 to 69) |

So with 0015 the Browser is not left out any more. Settings, which fits, stays at 10 to 12 ms. The first drags after a
start of the desktop lose more refreshes than later ones.

## What 0010 and 0011 save

A POCO X3 NFC (Adreno 618, 1080x2400 at 120 Hz), its own session, GNOME Shell's GPU time a frame, times the clock it
ran at, in millions of cycles; the last two columns are two runs each, with the desktop started afresh:

| Gesture | 0001-0005 | with 0010 | with 0010 and 0011 |
| --- | --- | --- | --- |
| a GTK 4 page scrolled | 2.0 | 0.63, 0.62 | 0.55, 0.52 |
| the shade pulled | 2.9 | 3.1, 3.2 | 2.0, 1.9 |
| quick settings opened | 3.1 | 3.1, 3.0 | 2.0, 1.9 |
| back to the home screen | 1.6 | 1.6, 1.6 | 1.2, 1.2 |
| the app drawer opened | 1.3 | 1.3, 1.3 | 1.0, 1.0 |

0010 does nothing for a frame that is redrawn all over, as the shade's, the home screen's and the drawer's are. Small
shapes far apart over and under translucent cards, where the stencil might have won, go from 2.74 to 1.58, and the buffer
500 such redraws built up is pixel for pixel a full repaint of the scene. The POCO's device package sets 0011's variable
(`image/poco/60-poco-scanout.conf`); a device with a 10-bit panel must not.

## Builds that carry them

**mutter 51.0-3+gp1** (`libmutter-51-0`, `gir1.2-mutter-51`, `mutter-common`, `mutter-common-bin`), in the
VibeOS apt archive (component `mutter`, with its source package) and in the system image (0.1.4.3 and later):
Debian's `mutter` 51.0-3 (`mutter_51.0-3.dsc`, sha256
`c8277b85d7cd80f11c9c47fe804573a248fb5e60e7dd888f37a31d5b9ad22759`) with these five after Debian's own series, and
the two symbols 0004 exports added to `debian/libmutter-51-0.symbols`. The archive's 51.0-3+gp1 source package
carries these patches in its `debian/patches/` under the project's former directory name;
[`image/build-mutter.sh`](../../image/build-mutter.sh) now puts them in `debian/patches/vibeos/`, so a rebuild has
the same patches and code but is not byte-identical to the archive's source package. To rebuild it:

    sudo image/build-mutter.sh OUTDIR       # Debian's mutter 51.0-3 + patches/mutter = 51.0-3+gp1

**mutter-mobile 51.1.mobile.22** in `/opt/gnome-mobile` (`lib/libmutter-51.so.0`, `lib/mutter-51/`), the
compositor of the phones' GNOME Shell mobile: the mobile shell project's
[mutter-mobile](https://gitlab.gnome.org/World/MobileShell/mutter-mobile) at tag 51.1.mobile.22 (commit
7e7b25f68c7719ebf3b651808824e0c8bd33020d). The system image's first copy was built on a phone on 5-7 November 2026
with 0001, 0002, 0003 and 0005. The one the phones run in 1:0.2.5, in `vibeos-mobile-shell` 51.1.mobile.22-1+vibeos1
(from `gnome-mobile-20261117-0005.tar`), has 0001-0005: its `lib/libmutter-51.so.0.0.0` (build-id
`0ddb0c84abd74166f8727b9ee8be6d4090757230`) exports 0004's two functions. It was built in the arm64 build chroot
with gcc 16.2.0-4 and is ninja's output as it is (the build directory's RPATH, its symbols kept).
[`image/build-mobile.sh`](../../image/build-mobile.sh) builds `/opt/gnome-mobile` from the tag with all eleven:

    sudo image/build-mobile.sh OUT.tar      # mutter-mobile + gnome-shell-mobile 51.1.mobile.22 + patches

`vibeos-mobile-shell` 51.1.mobile.22-1+vibeos2, built so on a POCO X3 NFC (natively) on 2026-12-29, has 0001-0011: its
`libmutter-51.so.0.0.0` has the build-id `2d3ce2bfe204ec064aa9951049b9df7e51d386c1`. It is not in the archive.

## Licence

GPL-2.0-or-later, as mutter.

## How this set was checked

- 51.0-3+gp1: the archive's source package carries these five (in its patch directory under the project's former
  name), byte-identical except 0004, whose description now says "vibeos" where the built copy had the project's
  former name (the code is the same). Debian's 51.0-3 with that series is file for file the build's tree, and the
  system image's `libmutter-51.so.0.0.0` matches the .deb the build's `.changes` lists.
- mutter-mobile in `/opt/gnome-mobile`: the build tree no longer exists. The shipped libraries carry the strings
  0001 and 0002 add, and their build times follow the commits of 0001-0003 and 0005 in this repository.
