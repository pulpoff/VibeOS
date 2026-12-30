/* vibeos-battery: how long the battery will last, the way Android estimates it: from how the phone has really been
 * used, asleep most of the time, rather than from the drain of the moment. UPower's TimeToEmpty is the drain of the
 * moment: measured with the screen on and someone using the phone, it says "3 h" at 55 % when that much charge lasts
 * the day.
 *
 * The history is UPower's own, the battery device's GetHistory "charge". upowerd stores a time, the level and the
 * state each time the level changes, keeps a week of them in /var/lib/upower, and stores the level the phone woke at
 * after each sleep (at logind's resume, or at its first refresh after one that sleepd made). So nothing of VibeOS
 * samples the battery, and nothing wakes the phone for it.
 *
 * The estimate is the level now over the average drain of the newest 24 hours on battery. Those hours are found
 * going back as far as UPower's week reaches, so a night on the charger is cut out and the day before it counts.
 * Until the history has 12 hours on battery (a new install, a phone that lived on its charger), a model stands in,
 * and the measured drain takes over from it in proportion to the hours it has. The model is a day 85 % asleep and
 * 15 % awake: the awake drain is UPower's of the moment, the asleep drain the device's measured one.
 *
 * Only GLib and GIO, with vibeos-locale.h for the clock time: an app's GTK-free core can build this file in. */
#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

/* UPower's device states */
typedef enum {
  VIBEOS_BATTERY_UNKNOWN = 0,
  VIBEOS_BATTERY_CHARGING = 1,
  VIBEOS_BATTERY_DISCHARGING = 2,
  VIBEOS_BATTERY_EMPTY = 3,
  VIBEOS_BATTERY_FULL = 4,
  VIBEOS_BATTERY_PENDING_CHARGE = 5,
  VIBEOS_BATTERY_PENDING_DISCHARGE = 6,
} VibeosBatteryState;

/* one entry of UPower's history: the level stored at a change, and the state the battery was in then. A state with
 * the level 0 is UPower's mark of its own start (after the phone was off, or upowerd restarted): what came before
 * it is not known. */
typedef struct {
  gint64 time;              /* Unix time, s */
  double percent;
  guint  state;             /* a VibeosBatteryState */
} VibeosBatteryPoint;

typedef struct {
  /* UPower's, now (its DisplayDevice) */
  gboolean present;         /* the device has a battery */
  double   percent;
  guint    state;           /* a VibeosBatteryState */
  gint64   time_to_empty;   /* at the drain of the moment, s; 0: not known */
  gint64   time_to_full;    /* s; 0: not known */
  /* the estimate */
  gint64   seconds_left;    /* s; 0: none (not on battery, or empty) */
  double   drain;           /* what it goes by, % an hour */
  double   measured_drain;  /* the history's, % an hour; 0 without one */
  double   measured_hours;  /* the hours on battery it is measured over, up to 24 */
  double   model_drain;     /* the model's, % an hour */
  double   weight;          /* the history's share of drain, 0 to 1 */
} VibeosBatteryEstimate;

/* the estimate from UPower: its DisplayDevice's level, state and times, then the battery's history. FALSE with @error
 * when UPower cannot be asked; a history it does not have or will not give means the model alone. The calls take a
 * few milliseconds: this may be called in a thread of the caller's. */
gboolean  vibeos_battery_estimate_sync   (VibeosBatteryEstimate *estimate, GCancellable *cancellable, GError **error);
/* the same in a thread of GIO's */
void      vibeos_battery_estimate_async  (GCancellable *cancellable, GAsyncReadyCallback callback, gpointer user_data);
gboolean  vibeos_battery_estimate_finish (GAsyncResult *result, VibeosBatteryEstimate *estimate, GError **error);

/* ---- the parts, for the tests ---- */

/* GetHistory's answer, (a(udu)) or a(udu) with the newest entry first, as a GArray of VibeosBatteryPoint with the
 * oldest first */
GArray   *vibeos_battery_history_parse   (GVariant *history);

/* The drain over the newest @span seconds on battery in @points (oldest first) up to @now, where the level is
 * @percent and the state @state: *@drop percent over *@seconds. Only the time between two entries with the battery
 * discharging at the first and a known state at the second counts, unless the level went up between them (a charge
 * UPower stored no entry for); from the newest entry to now only while it is discharging now. */
void      vibeos_battery_history_drain   (const VibeosBatteryPoint *points, guint n, gint64 now, double percent,
                                          guint state, gint64 span, double *drop, double *seconds);

/* The drain asleep, % an hour: the device's measured draw asleep, in mA, over what its battery holds (@full_mah, the
 * fuel gauge's charge_full: an old battery holds less; 0 when not known, then what the battery held new); a device
 * with no measured draw, 2 % an hour. @compatible: the device tree's compatible list, its strings each ended by a
 * NUL, @length bytes in all (NULL: none). */
double    vibeos_battery_sleep_drain_for (const char *compatible, gsize length, double full_mah);
/* this device's: its /proc/device-tree/compatible and its battery's charge_full */
double    vibeos_battery_sleep_drain     (void);

/* fills in @estimate's estimate from its UPower fields, @points (oldest first, as parsed) and @sleep_drain */
void      vibeos_battery_estimate_compute (VibeosBatteryEstimate *estimate, const VibeosBatteryPoint *points,
                                           guint n, gint64 now, double sleep_drain);

/* ---- in words ---- */

/* @seconds as far as an estimate can tell: to the quarter hour under 3 hours, to the hour under 2 days, as it is
 * under 15 minutes and from 2 days on (which are said as less than 15 minutes, more than 2 days) */
gint64    vibeos_battery_round           (gint64 seconds);

/* a time left, rounded: "Less than 15 min", "45 min", "2 h 30 min", "15 h", "1 day 4 h", "More than 2 days"; NULL for
 * none (0 or less). Newly allocated. */
char     *vibeos_battery_format_duration (gint64 seconds);

/* the time left as Android's battery page says it, from @now (local time; NULL: now): "Less than 15 min left",
 * "Until about 14:30", "Until about 14:30 tomorrow" (to the quarter hour), "About 1 day 4 h left", "More than 2 days
 * left"; NULL for none. Newly allocated. */
char     *vibeos_battery_format_left     (gint64 seconds, GDateTime *now);

G_END_DECLS
