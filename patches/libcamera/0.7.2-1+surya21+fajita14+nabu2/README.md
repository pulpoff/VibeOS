# libcamera 0.7.2-1+surya21+fajita14+nabu2

The libcamera the Galaxy S9's install zip carries: VibeOS's [+surya21+fajita14](../0.7.2-1+surya21+fajita14/) series,
unchanged, then ten patches for the Xiaomi Pad 5's cameras and for longer exposures on every camera whose sensor's
frame length can be set (`nabu-*`, the +nabu1 series), the Galaxy S10e's sensor properties (`s10e-0001`) and the
Galaxy S9's receiver and sensors (`starlte-0001`). Every patch keeps its author: the `From:` line of those taken
from git, the `Description:` header of the others; libcamera's own commits, cherry-picked with `-x`, keep theirs.

| Patch | Author | What it does |
| --- | --- | --- |
| the 36 in [+surya21+fajita14](../0.7.2-1+surya21+fajita14/)'s series | see there | +surya20's soft ISP, +surya21's GStreamer patch and the OnePlus 6T's 22, byte for byte the files there |
| `nabu-0001-ipa-simple-Lengthen-the-frame-for-a-longer-exposure.patch` | VibeOS | soft ISP: the exposure may lengthen the frame (VBLANK) up to 1/30 s, or as far as the app's FrameDurationLimits allow |
| `nabu-0002-libipa-Add-OV8856-and-OV13B10-helpers-and-properties.patch` | VibeOS | libipa: gain models and black level for the OV8856 and OV13B10; their unit cell size and colour-bar test pattern |
| `nabu-0004-ipa-simple-af-Time-the-waits-by-the-real-frame-rate.patch` | VibeOS | autofocus: waits timed at the stream's measured frame rate, the lens's `settleTime` from the tuning file, the first scan once the exposure has settled, AfTrigger handled from the next frame, `fineSteps: 3` |
| `nabu-0005-gstreamer-Apply-the-controls-only-to-a-queued-request.patch` | VibeOS | libcamerasrc: a control set while streaming is no longer lost with a request that found no buffer |
| `nabu-0006-gstreamer-Expose-AfTrigger-and-AfState.patch` | VibeOS | libcamerasrc: `af-trigger` and `af-state`, for a tap to focus |
| `nabu-0008-software_isp-Autofocus-measures-where-the-app-asks.patch` | VibeOS | soft ISP: AfMetering windows and AfWindows set where the focus measure is taken; the middle third without |
| `nabu-0009-pipeline-simple-Start-FrameDurationLimits-reach-the-soft-ISP.patch` | VibeOS | simple pipeline: the frame rate asked for at start (libcamerasrc's 30 fps by default) reaches the soft ISP, which sets the frame length |
| `nabu-0010-software_isp-GPU-debayer-Bayer-phase-and-texels-from-one-pixel.patch` | VibeOS | GPU debayer: a pixel's Bayer colour and the texels it reads come from the same pixel number (the S10e's magenta rows); the frame's edges read mirrored (tinted first and last rows and columns); a test, `test/debayer-egl` |
| `nabu-0011-ipa-simple-agc-Stretch-the-frame-only-at-the-highest-gain.patch` | VibeOS | auto exposure: past 1/30 s the frame stretches only once the analogue gain is at its highest, and comes back first when the light returns |
| `nabu-0012-gstreamer-Expose-FrameDurationLimits.patch` | VibeOS | libcamerasrc: `frame-duration-limits`, so that a camera app can allow 1/15 s for photos and hold 30 fps for videos |
| `s10e-0001-libcamera-sensor-Add-the-Galaxy-S10e-s-sensor-properties.patch` | pulpoff | sensor properties of the S10e's S5K2L4, S5K3P9 and S5K3J1: delays measured on the phone (exposure and gain 2 frames, VBLANK 1), unit cell sizes, the s5k3p9 driver's test patterns |
| `starlte-0001-libcamera-Add-the-Galaxy-S9-s-receiver-and-sensors.patch` | pulpoff | the S9's exynos9810-csis receivers in the simple pipeline with the soft ISP; sensor helpers (gain code 32 x gain, black level 64 at 10 bits) and properties for its rear S5K2L3 and front S5K3H1; no sensor delays yet |

`series` lists all 48 in the order they are applied, after Debian's own `debian/patches/series`
(`skip_failing_tests.patch`, `Fix_detection_tensorflow-lite.patch`). nabu-0003 and nabu-0007 were dropped before
+nabu1 and are not part of it.

## What changes for other cameras

- nabu-0001: in the dark the frame of every sensor whose VBLANK control has a range grows from the mode's own length
  up to 1/30 s, so the exposure is no longer capped at a fast mode's frame time. Sensors whose VBLANK cannot be set
  keep the old behaviour.
- nabu-0004: the autofocus waits of every camera with a lens are the times they were meant to be at any frame rate.
- nabu-0005 lets a control an app sets while the camera runs arrive; nabu-0006 and nabu-0012 add libcamerasrc
  properties, which change nothing unless set.
- nabu-0008: only an app that sets AfMetering windows sees a change.
- nabu-0009: a soft-ISP camera started with FrameDurationLimits runs at the rate asked (30 fps by libcamerasrc's
  default) instead of its mode's fastest.
- nabu-0010: on the GPU debayer the first and last rows and columns are no longer tinted, and cameras with 16-bit raw
  words (the S10e's) no longer get rows or columns of the wrong colour.
- nabu-0011 changes nothing where the longest frame allowed is 1/30 s or less.
- nabu-0002, s10e-0001 and starlte-0001 act only on their own sensors and receivers.

## Base

Debian source package `libcamera` 0.7.2-1 (`libcamera_0.7.2-1.dsc`, sha256
`b162125bb8d26641b3b71ed32d344a06ae7fb4e732043db7a081615ffd039983`).

## Rebuild

    apt-get source libcamera=0.7.2-1        # or dget the .dsc from snapshot.debian.org
    cd libcamera-0.7.2
    cp PATCHES/libcamera/0.7.2-1+surya21+fajita14+nabu2/*.patch debian/patches/
    cat PATCHES/libcamera/0.7.2-1+surya21+fajita14+nabu2/series >> debian/patches/series
    dch -v 0.7.2-1+surya21+fajita14+nabu2 -D unstable "VibeOS: the +nabu1 series, the Galaxy S10e's sensor properties and the Galaxy S9's receiver and sensors"
    dpkg-buildpackage -b -uc -us            # on arm64

## Shipped in

The Galaxy S9 zip r3 (s9-0.3.1-2): `libcamera0.7`, `libcamera-ipa`, `libcamera-v4l2` and `gstreamer1.0-libcamera`
0.7.2-1+surya21+fajita14+nabu2, built from this folder.

## How this folder was checked

The 48 patch files and `series` are the ones the S9 build's source tree carried (its `debian/patches`, its series'
lines 3 to 50), byte for byte; its tree outside `debian/` is Debian's 0.7.2-1, and its `debian/` differs from
Debian's only in the changelog, the series and the 48 patches. Debian's 0.7.2-1 with Debian's series and then this
`series` applied (`patch -p1`, no fuzz reported, no rejects) gives the same tree, outside `debian/`, as that build's
source with its own series applied (`diff -r`). The 36 files from +surya21+fajita14 are byte for byte the files in
that folder.

## Licence

LGPL-2.1-or-later, as the files they change, except the +surya20 changes to the BSD-2-Clause shader
`src/libcamera/shaders/bayer_1x_packed.frag`; see Debian's `debian/copyright`. The tuning files are CC0-1.0, as
`uncalibrated.yaml`.
