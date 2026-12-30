# WebKitGTK 2.54.6-1+neo9

2.54.6-1+neo8 and five more patches, for pages that follow the finger and scroll evenly at 120 Hz. The eight patches
of +neo8 and `debian.diff` are the same byte for byte.

| Patch | What it does |
| --- | --- |
| `touch-scroll-resample.patch` | GTK: touch scrolling resampled to the frame clock (a 240 Hz touchscreen sent 0-3 scroll steps per frame) |
| `gtk-full-refresh-rate.patch` | GTK: pages render at the display's refresh rate, not near 60 fps |
| `cross-gir-scanner-target.patch` | cross-building with clang: the GObject-introspection scanner is given the target |
| `display-link-panel-refresh.patch` | the display link at the panel's real rate: the KMS connector found by name, rotated panels, the screen off and on, GTK's timer fallback at the monitor's rate |
| `kinetic-fling-android.patch` | touch fling as on Android: OverScroller's spline, VelocityTracker's velocity |
| `display-link-frame-clock.patch` | GTK: the display link ticks on the window's GTK frame clock, not on its own vblank thread |
| `gtk-dmabuf-release-on-texture-destroy.patch` | GTK: a DMA-BUF buffer goes back to the web process only once GTK has dropped every texture built on it |
| `gtk-dmabuf-release-never-waits-forever.patch` | GTK: that release never waits forever, and the web process holds at most 6 buffers |
| `gtk-next-picture-ahead.patch` | GTK: the web process may draw one picture ahead of the window's frame |
| `compositor-waits-for-scroll-step.patch` | while a page scrolls, its other changes go with the scroll's next step, not in a picture of their own |
| `scrolling-thread-even-steps.patch` | a scroll moves on the scrolling thread, by one step a refresh, as long as the frames are apart |
| `touch-scroll-even-lag.patch` | GTK: the finger's place is looked up at evenly spaced times |
| `touch-scroll-unrounded.patch` | a finger's steps add up unrounded, and the page moves by the screen's pixels, not the page's |

`series` lists them in order; they go after Debian's own `debian/patches/series`, and apply to 2.54.6-1 at fuzz 0.

## What it changes

Measured on a POCO X3 NFC (120 Hz, 3 screen pixels to the page's one), with the phone's own touchscreen driven by a
program, the two engines by turns.

A finger that drags a page by 80 screen pixels, of which the first 9 are the drag's threshold:

| The drag takes | the page should move | +neo8 | +neo9 |
| --- | --- | --- | --- |
| 200 ms | 71 | 67-69 | 70-71 |
| 500 ms | 71 | 59-60 | 71 |
| 1 s | 71 | 103-106 | 71 |
| 2 s | 71 | 6-15 | 71 |
| 4 s | 71 | 3 | 71 |

The page lies about 35 ms behind the finger, not 42. In a slow drag it is off the finger's even path by 0.6 to 0.9
screen pixels (rms), not by 8 to 10.

Flings, screen refreshes with a new picture per second while the page moves (120 is all of them), and the share of
refreshes without one:

| Site | +neo8 | +neo9 |
| --- | --- | --- |
| ixbt.com | 85, 29 % missed | 109, 10 % |
| gazeta.ru | 99, 17 % | 113, 5 % |
| cnn.com | 100, 17 % | 105, 13 % |
| nytimes.com | 96, 20 % | 106, 12 % |

(+neo8: three rounds of four flings on each site; +neo9: two.)

In battery use the two are alike (about 2.1 W on ixbt.com and 2.7 W on nytimes.com while flinging, screen on), and so
are memory and the CPU at rest.

## Base

Debian source package `webkit2gtk` 2.54.6-1 (`webkit2gtk_2.54.6-1.dsc`, sha256
`46f25eae7c848c293001f941cff9c3bbb0e26b16d1bca74e2d0ad47bbadc5e6b`), fetched through sid's signed index (InRelease
good, Sources.xz by hash).

## The build

The archive's debs were built as +neo1 to +neo8 were: cross for arm64, `dpkg-buildpackage -a arm64 -B -d
-Pcross,nocheck,nodoc`, `parallel=8`, on the build host gpu (CPUs 4-11, nice 16), in a byte copy of the WebKit lane's
sid chroot that +neo8 was built in. The build packages are +neo8's, all 593 at the same versions (clang 21.1.8, the
arm64 cross gcc 16.2.0, libc 2.43, libjxl 0.11.2), so the debs depend on what +neo8's do (`libjxl0.11`, libc 2.43).
`gtk-next-picture-ahead.patch` applies at an offset of 54 lines (fuzz 0); the other twelve apply as they are.

The patches were first built natively on arm64, in a Debian sid virtual machine of 2026-12-30 (`dpkg-buildpackage -B
-d -Pnocheck,nodoc`); that build needed `libjxl0.13` and libc 2.44 and was not published.
