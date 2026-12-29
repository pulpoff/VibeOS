/* vibeos-battery: see vibeos-battery.h. */
#include "vibeos-battery.h"

#include <glib/gi18n-lib.h>
#include <math.h>
#include <string.h>
#include "vibeos-locale.h"

#define UPOWER         "org.freedesktop.UPower"
#define UPOWER_PATH    "/org/freedesktop/UPower"
#define DEVICE         UPOWER ".Device"
#define DISPLAY_DEVICE UPOWER_PATH "/devices/DisplayDevice"
#define PROPERTIES     "org.freedesktop.DBus.Properties"
#define CALL_TIMEOUT_MS 3000

#define HOUR 3600
#define DAY  (24 * HOUR)
/* the history is asked for UPower's whole week, every entry of it (with fewer than this it averages none) */
#define HISTORY_SPAN   (7 * DAY)
#define HISTORY_POINTS 1000000
/* the newest day on battery is what the drain is measured over; from 12 hours of it on, the measure alone */
#define MEASURE_SPAN   DAY
#define TRUST_HOURS    12.0
/* the model's day: the owner's 80 to 90 % asleep */
#define ASLEEP 0.85
/* awake, when UPower knows no drain: a phone in use with its screen on, % an hour (its readings, held to a sane
 * range: a moment's reading can be anything) */
#define AWAKE_DRAIN 15.0
#define AWAKE_MIN   1.0
#define AWAKE_MAX   60.0
/* asleep on a device with no measured draw, % an hour: on the cautious side of the phones measured below */
#define SLEEP_DRAIN 2.0
/* no estimate is longer than a month */
#define LEFT_MAX (30 * DAY)

#define POWER_SUPPLY "/sys/class/power_supply"

/* ---- asleep ---- */

/* The devices' draw asleep (the screen off, sleepd's sleeps and wakes, the AOD's), as measured on battery overnight,
 * and what their battery holds new */
static const struct {
  const char *compatible;
  double      sleep_ma, design_mah;
} sleepers[] = {
  /* the Galaxy S10e: a steady 73 to 77 mAh an hour through an 8 h night (2026-12-22); the S10, the S10+ and the S10
   * 5G sleep on the same kernel and sleepd */
  { "samsung,beyond0lte", 75, 3100 },
  { "samsung,beyond1lte", 75, 3400 },
  { "samsung,beyond2lte", 75, 4100 },
  { "samsung,beyondx", 75, 4500 },
  /* the POCO X3 NFC: 3 % of its 5160 mAh in 8 h (2026-12-22) */
  { "xiaomi,surya", 20, 5160 },
  /* the Mi Pad 5: under 1 % of its 8720 mAh in 8 h (2026-12-22) */
  { "xiaomi,nabu", 11, 8720 },
};

double
vibeos_battery_sleep_drain_for (const char *compatible, gsize length, double full_mah)
{
  for (gsize at = 0; compatible && at < length;) {
    const char *name = compatible + at;
    gsize len = strnlen (name, length - at);
    for (guint i = 0; i < G_N_ELEMENTS (sleepers); i++) {
      if (strlen (sleepers[i].compatible) != len || strncmp (name, sleepers[i].compatible, len))
        continue;
      /* a gauge's reading far from what the battery held new is no reading */
      double design = sleepers[i].design_mah;
      double full = full_mah >= 0.4 * design && full_mah <= 1.2 * design ? full_mah : design;
      return 100 * sleepers[i].sleep_ma / full;
    }
    at += len + 1;
  }
  return SLEEP_DRAIN;
}

/* the phone's own battery: a supply of type Battery that is not a device's (scope Device), or NULL */
static char *
battery_dir (void)
{
  g_autoptr (GDir) d = g_dir_open (POWER_SUPPLY, 0, NULL);
  for (const char *name; d && (name = g_dir_read_name (d));) {
    g_autofree char *path = g_build_filename (POWER_SUPPLY, name, NULL);
    g_autofree char *type_file = g_build_filename (path, "type", NULL);
    g_autofree char *scope_file = g_build_filename (path, "scope", NULL);
    g_autofree char *type = NULL, *scope = NULL;
    if (!g_file_get_contents (type_file, &type, NULL, NULL) || strcmp (g_strstrip (type), "Battery"))
      continue;
    if (g_file_get_contents (scope_file, &scope, NULL, NULL) && !strcmp (g_strstrip (scope), "Device"))
      continue;
    return g_steal_pointer (&path);
  }
  return NULL;
}

/* what the battery holds now, mAh; 0 when its gauge does not say */
static double
battery_full_mah (void)
{
  g_autofree char *dir = battery_dir ();
  g_autofree char *file = dir ? g_build_filename (dir, "charge_full", NULL) : NULL;
  g_autofree char *text = NULL;
  if (!file || !g_file_get_contents (file, &text, NULL, NULL))
    return 0;
  gint64 uah = g_ascii_strtoll (text, NULL, 10);
  return uah > 0 ? uah / 1000.0 : 0;
}

double
vibeos_battery_sleep_drain (void)
{
  g_autofree char *compatible = NULL;
  gsize length = 0;
  if (!g_file_get_contents ("/proc/device-tree/compatible", &compatible, &length, NULL))
    return SLEEP_DRAIN;
  return vibeos_battery_sleep_drain_for (compatible, length, battery_full_mah ());
}

/* ---- the history ---- */

GArray *
vibeos_battery_history_parse (GVariant *history)
{
  GArray *points = g_array_new (FALSE, FALSE, sizeof (VibeosBatteryPoint));
  if (!history)
    return points;
  g_autoptr (GVariant) list = g_variant_is_of_type (history, G_VARIANT_TYPE ("(a(udu))"))
                              ? g_variant_get_child_value (history, 0)
                              : g_variant_is_of_type (history, G_VARIANT_TYPE ("a(udu)")) ? g_variant_ref (history)
                                                                                           : NULL;
  if (!list)
    return points;
  gsize n = g_variant_n_children (list);
  g_array_set_size (points, n);
  for (gsize i = 0; i < n; i++) {
    guint32 time, state;
    double percent;
    g_variant_get_child (list, i, "(udu)", &time, &percent, &state);
    /* newest first in the answer, oldest first here */
    g_array_index (points, VibeosBatteryPoint, n - 1 - i) = (VibeosBatteryPoint) { time, percent, state };
  }
  return points;
}

void
vibeos_battery_history_drain (const VibeosBatteryPoint *points, guint n, gint64 now, double percent, guint state,
                              gint64 span, double *drop, double *seconds)
{
  double d = 0, s = 0;
  /* the end of the stretch before each entry, going back: now first, then each newer entry; usable when the battery
   * is known at it */
  gint64 end = now;
  double end_percent = percent;
  gboolean end_known = state == VIBEOS_BATTERY_DISCHARGING;
  for (guint i = n; i-- > 0 && s < span;) {
    const VibeosBatteryPoint *p = &points[i];
    /* an entry after now: the clock was set back since */
    if (p->time > now) {
      end_known = FALSE;
      continue;
    }
    if (end_known && p->state == VIBEOS_BATTERY_DISCHARGING && end > p->time && p->percent >= end_percent) {
      double dt = end - p->time, taken = MIN (dt, span - s);
      d += (p->percent - end_percent) * taken / dt;
      s += taken;
    }
    end = p->time;
    end_percent = p->percent;
    end_known = p->state != VIBEOS_BATTERY_UNKNOWN;
  }
  *drop = d;
  *seconds = s;
}

/* ---- the estimate ---- */

void
vibeos_battery_estimate_compute (VibeosBatteryEstimate *e, const VibeosBatteryPoint *points, guint n, gint64 now,
                                 double sleep_drain)
{
  double drop = 0, seconds = 0;
  vibeos_battery_history_drain (points, n, now, e->percent, e->state, MEASURE_SPAN, &drop, &seconds);
  e->measured_hours = seconds / HOUR;
  /* (a level that has not moved yet: under a percent in that time, said as one) */
  e->measured_drain = seconds > 0 ? MAX (drop, 1.0) / e->measured_hours : 0;

  double awake = e->time_to_empty > 0 && e->percent > 0 ? e->percent * HOUR / e->time_to_empty : AWAKE_DRAIN;
  e->model_drain = ASLEEP * sleep_drain + (1 - ASLEEP) * CLAMP (awake, AWAKE_MIN, AWAKE_MAX);
  e->weight = CLAMP (e->measured_hours / TRUST_HOURS, 0, 1);
  e->drain = e->weight * e->measured_drain + (1 - e->weight) * e->model_drain;
  e->seconds_left = e->state == VIBEOS_BATTERY_DISCHARGING && e->percent > 0 && e->drain > 0
                    ? (gint64) MIN (e->percent / e->drain * HOUR, LEFT_MAX)
                    : 0;
}

static GVariant *
call (GDBusConnection *bus, const char *path, const char *iface, const char *method, GVariant *args,
      const char *reply, GCancellable *cancellable, GError **error)
{
  return g_dbus_connection_call_sync (bus, UPOWER, path, iface, method, args, G_VARIANT_TYPE (reply),
                                      G_DBUS_CALL_FLAGS_NONE, CALL_TIMEOUT_MS, cancellable, error);
}

/* the battery's history: the first device UPower lists that is a battery powering the phone and keeps one (as
 * Settings' chart finds it); NULL without */
static GVariant *
read_history (GDBusConnection *bus, GCancellable *cancellable)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) devices = call (bus, UPOWER_PATH, UPOWER, "EnumerateDevices", NULL, "(ao)", cancellable,
                                       &error);
  if (!devices) {
    g_debug ("battery: no devices: %s", error->message);
    return NULL;
  }
  g_autofree const char **paths = NULL;
  g_variant_get (devices, "(^a&o)", &paths);
  for (guint i = 0; paths && paths[i]; i++) {
    g_autoptr (GVariant) all = call (bus, paths[i], PROPERTIES, "GetAll", g_variant_new ("(s)", DEVICE), "(a{sv})",
                                     cancellable, NULL);
    g_autoptr (GVariant) props = all ? g_variant_get_child_value (all, 0) : NULL;
    guint32 type = 0;
    gboolean supply = FALSE, history = FALSE;
    if (!props)
      continue;
    g_variant_lookup (props, "Type", "u", &type);
    g_variant_lookup (props, "PowerSupply", "b", &supply);
    g_variant_lookup (props, "HasHistory", "b", &history);
    if (type != 2 || !supply || !history)
      continue;
    GVariant *v = call (bus, paths[i], DEVICE, "GetHistory",
                        g_variant_new ("(suu)", "charge", HISTORY_SPAN, HISTORY_POINTS), "(a(udu))", cancellable,
                        &error);
    if (!v)
      g_debug ("battery: no history: %s", error->message);
    return v;
  }
  return NULL;
}

gboolean
vibeos_battery_estimate_sync (VibeosBatteryEstimate *e, GCancellable *cancellable, GError **error)
{
  memset (e, 0, sizeof *e);
  g_autoptr (GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, cancellable, error);
  if (!bus)
    return FALSE;
  g_autoptr (GVariant) all = call (bus, DISPLAY_DEVICE, PROPERTIES, "GetAll", g_variant_new ("(s)", DEVICE),
                                   "(a{sv})", cancellable, error);
  if (!all)
    return FALSE;
  g_autoptr (GVariant) props = g_variant_get_child_value (all, 0);
  g_variant_lookup (props, "IsPresent", "b", &e->present);
  g_variant_lookup (props, "Percentage", "d", &e->percent);
  g_variant_lookup (props, "State", "u", &e->state);
  g_variant_lookup (props, "TimeToEmpty", "x", &e->time_to_empty);
  g_variant_lookup (props, "TimeToFull", "x", &e->time_to_full);
  if (!e->present || e->state != VIBEOS_BATTERY_DISCHARGING)
    return TRUE;

  g_autoptr (GVariant) history = read_history (bus, cancellable);
  g_autoptr (GArray) points = vibeos_battery_history_parse (history);
  vibeos_battery_estimate_compute (e, (VibeosBatteryPoint *) points->data, points->len,
                                   g_get_real_time () / G_USEC_PER_SEC, vibeos_battery_sleep_drain ());
  return TRUE;
}

static void
estimate_thread (GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
  VibeosBatteryEstimate *e = g_new0 (VibeosBatteryEstimate, 1);
  GError *error = NULL;
  if (vibeos_battery_estimate_sync (e, cancellable, &error))
    g_task_return_pointer (task, e, g_free);
  else {
    g_free (e);
    g_task_return_error (task, error);
  }
}

void
vibeos_battery_estimate_async (GCancellable *cancellable, GAsyncReadyCallback callback, gpointer user_data)
{
  g_autoptr (GTask) task = g_task_new (NULL, cancellable, callback, user_data);
  g_task_set_source_tag (task, vibeos_battery_estimate_async);
  g_task_run_in_thread (task, estimate_thread);
}

gboolean
vibeos_battery_estimate_finish (GAsyncResult *result, VibeosBatteryEstimate *estimate, GError **error)
{
  g_autofree VibeosBatteryEstimate *e = g_task_propagate_pointer (G_TASK (result), error);
  if (!e)
    return FALSE;
  *estimate = *e;
  return TRUE;
}

/* ---- in words ---- */

#define QUARTER (15 * 60)

gint64
vibeos_battery_round (gint64 seconds)
{
  if (seconds < QUARTER)
    return MAX (seconds, 0);
  if (seconds < 3 * HOUR)
    return (seconds + QUARTER / 2) / QUARTER * QUARTER;
  if (seconds < 2 * DAY)
    return (seconds + HOUR / 2) / HOUR * HOUR;
  return seconds;
}

char *
vibeos_battery_format_duration (gint64 seconds)
{
  if (seconds <= 0)
    return NULL;
  if (seconds < QUARTER)
    /* TRANSLATORS: a battery's time left, under a quarter of an hour */
    return g_strdup (_("Less than 15 min"));
  gint64 r = vibeos_battery_round (seconds);
  int h = (int) (r / HOUR), m = (int) (r % HOUR / 60);
  if (r < HOUR)
    /* TRANSLATORS: a battery's time left, in minutes */
    return g_strdup_printf (_("%d min"), m);
  if (r < DAY)
    /* TRANSLATORS: a battery's time left, in hours and minutes; then in hours */
    return m ? g_strdup_printf (_("%d h %d min"), h, m) : g_strdup_printf (_("%d h"), h);
  if (r < 2 * DAY)
    /* TRANSLATORS: a battery's time left, one day and some hours; then one day */
    return h > 24 ? g_strdup_printf (_("1 day %d h"), h - 24) : g_strdup (_("1 day"));
  /* TRANSLATORS: a battery's time left, two days or more */
  return g_strdup (_("More than 2 days"));
}

/* the days from @from's date to @to's */
static int
days_apart (GDateTime *from, GDateTime *to)
{
  g_autoptr (GDate) a = g_date_new_dmy (g_date_time_get_day_of_month (from), g_date_time_get_month (from),
                                        g_date_time_get_year (from));
  g_autoptr (GDate) b = g_date_new_dmy (g_date_time_get_day_of_month (to), g_date_time_get_month (to),
                                        g_date_time_get_year (to));
  return g_date_days_between (a, b);
}

char *
vibeos_battery_format_left (gint64 seconds, GDateTime *now)
{
  if (seconds <= 0)
    return NULL;
  if (seconds < QUARTER)
    /* TRANSLATORS: what the battery page says when it may be empty within a quarter of an hour */
    return g_strdup (_("Less than 15 min left"));
  if (seconds < DAY) {
    /* when it runs out, to the quarter hour, on the battery page's clock: today or tomorrow (a quarter hour's
     * rounding past the midnight after that is said as a day, below) */
    g_autoptr (GDateTime) local = now ? g_date_time_ref (now) : g_date_time_new_now_local ();
    gint64 at = (g_date_time_to_unix (local) + seconds + QUARTER / 2) / QUARTER * QUARTER;
    g_autoptr (GDateTime) utc = g_date_time_new_from_unix_utc (at);
    g_autoptr (GDateTime) end = g_date_time_to_timezone (utc, g_date_time_get_timezone (local));
    int days = days_apart (local, end);
    if (days <= 1) {
      g_autofree char *clock = vibeos_format_time (end);
      /* TRANSLATORS: when the battery will run out: %s is a time of day ("14:30", "2:30 PM"), today; then
       * tomorrow */
      return days ? g_strdup_printf (_("Until about %s tomorrow"), clock)
                  : g_strdup_printf (_("Until about %s"), clock);
    }
  }
  if (vibeos_battery_round (seconds) < 2 * DAY) {
    g_autofree char *duration = vibeos_battery_format_duration (seconds);
    /* TRANSLATORS: %s is a battery's time left of a day or more ("1 day 4 h") */
    return g_strdup_printf (_("About %s left"), duration);
  }
  /* TRANSLATORS: what the battery page says when it lasts two days or more */
  return g_strdup (_("More than 2 days left"));
}
