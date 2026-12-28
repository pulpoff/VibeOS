/* The screen's brightness as Settings' slider shows it and sets it: the app's and the tests'.
 *
 * Mutter owns the backlight: its DisplayConfig lists it (the Backlight property: a serial, then each panel's
 * connector, min, max and value) and sets it (SetBacklight), and the shell's brightness slider goes through the
 * same object. Writing /sys behind mutter's back would leave the shell's slider and its saved level behind.
 *
 * Mutter's Backlight property is a snapshot, though: mutter makes it again only at a monitor change and after its own
 * SetBacklight or ChangeBacklight (update_backlight in meta-monitor-manager.c, mutter 51). The shell's slider, auto
 * brightness, the idle dim and the brightness keys set mutter's backlight from inside the shell's process (a
 * MetaBacklight's brightness), and a backlight that changes in /sys reaches mutter's backlight on its uevent: none of
 * them makes the property again. The Galaxy S9 started at 1000 of 1000 (systemd-backlight's level from before), the
 * shade's slider went down to 187, auto followed the light, and the property still said 1000: Settings showed its
 * slider at the end (owner, 12-28). So the level shown is the shell's own slider's, vibeos.Shell Brightness, which the
 * shell announces as it moves (service.js); mutter's value only where no shell gives one (no vibeos.Shell on the bus,
 * or its Brightness -1: no backlight the shell drives). Mutter's listing still names the panel and the serial that
 * SetBacklight takes.
 *
 * The slider stands where the shell's does: VibeOS's brightness.js maps its slider to the backlight on the power
 * NS_BRIGHTNESS_GAMMA (1.9), so that the levels comfortable indoors are not all in the first fifth. The two must agree,
 * or one slider would jump when the other moves. Adaptive brightness (brightness.js too) keeps a level set here as its
 * offset from the light's level.
 *
 * Both properties are followed whether a change comes with its value or invalidated (then asked for again). */
#pragma once

#include <gio/gio.h>

#define NS_BRIGHTNESS_GAMMA 1.9

typedef struct _NsBrightness NsBrightness;

/* told once both have answered, and from then on whenever ns_brightness_found or ns_brightness_level would say
 * something else */
typedef void (*NsBrightnessChanged) (NsBrightness *brightness, gpointer data);

/* mutter's DisplayConfig and vibeos.Shell on the session bus, asked at once */
NsBrightness *ns_brightness_new (NsBrightnessChanged changed, gpointer data);
/* nothing is told after this */
void          ns_brightness_free (NsBrightness *brightness);

/* mutter lists a panel that is on, with a range to set */
gboolean      ns_brightness_found (NsBrightness *brightness);
/* the slider's place, 0..1: the shell's slider, or mutter's value on the curve without one; -1 with neither. While
 * vibeos.Shell is away (the shell's extension loaded again) its last level stays: mutter's could be long gone. */
double        ns_brightness_level (NsBrightness *brightness);
/* the panel's backlight set, through mutter (SetBacklight), to the slider at LEVEL (0..1) */
void          ns_brightness_set_level (NsBrightness *brightness, double level);

/* the backlight's value for the slider at LEVEL on a range of MIN..MAX, never 0 (a backlight whose range starts at 0
 * would go dark at the slider's start: the darkest step is 1), and the slider's place for a VALUE */
int           ns_brightness_value_for (double level, int min, int max);
double        ns_brightness_level_for (int value, int min, int max);
