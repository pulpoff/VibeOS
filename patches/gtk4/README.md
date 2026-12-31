# GTK 4.24.1: edges are worked out once per rectangle, not for every pixel

GTK draws every texture and every plain surface with a pixel program that works out, for each pixel, how much of it the
rectangle covers. That smooths an edge that lies between two pixels. Nearly every rectangle of an app lies on the pixel
grid, and the answer is 1 for all of its pixels. On an Adreno 618 this took 60 % of the time of drawing a texture.

| Patch | What it does |
| --- | --- |
| `0001-gsk-gpu-decide-once-per-rect-whether-its-edges-need-antialiasing.patch` | the vertex program decides it for the whole rectangle, where positions are device pixels and its edges on the grid; the pixel program compares one number. Turned and tilted drawing keeps its smooth edges |
| `0002-frame-clock-paint-what-comes-after-an-empty-cycle-in-the-same-refresh.patch` | the frame clock paints a picture that comes after a cycle with nothing to paint at once, not a refresh later |

It belongs in GTK itself: nothing in it is VibeOS's or a phone's. It has not been offered there yet.

0002 needs GTK built: the part below is about 0001 only.

## Without building GTK

The programs are files in GTK's library, and GLib can take others in their place. `build-programs.sh` makes them from
Debian's source with the patch, with glslc and in a few seconds:

    patches/gtk4/build-programs.sh gtk4-4.24.1 OUT      # OUT/vulkan (66 files), OUT/version

As `/usr/share/vibeos/gsk` they serve every app of the session that draws with Vulkan, by `60-vibeos-gsk` in
`/usr/lib/systemd/user-environment-generators`, which sets `G_RESOURCE_OVERLAYS`. It does so only over the GTK version
they were made from: another one's programs may expect other data. GLib writes a line to the journal for each file an app
takes, some fifteen an app. The package that would install them is not changed here.

## Measured

A POCO X3 NFC (Adreno 618, 1080x2400), 2026-12-31, millions of GPU cycles (time on the GPU times its clock):

| | GTK 4.24.1 | with the patch |
| --- | --- | --- |
| an app that moves five textures over the whole screen for 2.5 s | 461 to 481 | 188 to 203 |
| the desktop meanwhile | 157 to 173 | 125 to 131 |
| Settings scrolled, each picture, its page kept in textures (libspongy's strips) | 1.51 | 0.74 |
| Settings scrolled, each picture, drawn anew each time | 2.26 | 2.26 |

The last row has not changed: there the time goes into the hundreds of small things on the page.

`test/scenes.c` paints 90 scenes: colours, textures, gradients, text, clips and opacity, upright, turned by 17 and 90
degrees, mirrored, tilted and in perspective, at five scales and three offsets from the pixel grid. `test/compare.py`
compares two runs: with the patch no value of any pixel is off by more than 2 of 255 (the old arithmetic often gave
0.9999 for 1). OpenGL uses the same source; it has not been measured with the patch.

## What 0002 does for the Browser

The Browser's page under a slow finger on a POCO X3 NFC (120 Hz), 2026-12-31, each picture followed from the finger's
report to the panel; six starts of the Browser with each GTK in mixed order, three times two drags each. The desktop
draws the Browser the old way here (`MUTTER_TOUCH_ONE_REFRESH_NOT`, patches/mutter):

| | GTK 4.24.1 | with 0002 |
| --- | --- | --- |
| finger to panel, median of the 18 | 25.1 ms | 17.6 ms |
| lowest and highest | 16.7 to 27.3 ms | 16.7 to 20.4 ms |
| refreshes with nothing new, of about 348 | 39 (3 to 97) | 52 (8 to 97) |
| pictures a second in a fling | 117 to 120 | 116 to 119 |

With the desktop's one refresh it does not help: page, window and desktop take 9.9 ms one after the other, a refresh has
8.3, and every second picture is late with both.
