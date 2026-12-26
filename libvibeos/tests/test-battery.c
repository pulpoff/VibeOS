/* test-battery: the battery's time left (vibeos-battery.h). UPower's history as GetHistory answers it, read in
 * order; the drain measured over the newest day on battery, with the charging, UPower's restarts and a clock set back
 * cut out; each device's drain asleep; the model on its own without a history (the owner's "50-60 % is enough for
 * 12-18 h, not 3 h" with UPower's 3 h of the moment), its blend into the measure as the history grows, and the
 * measure alone after 12 hours; and the time in words, rounded, as Android's battery page says it.
 *
 * Histories are made as upowerd 1.90 stores them for a gauge that counts whole percents: an entry each time the level
 * changes, with the state at that moment, and none when only the state changes. */
#include "vibeos-battery.h"

#include <math.h>
#include <string.h>

#define HOUR 3600
#define DAY  (24 * HOUR)
#define NOW  ((gint64) 1798279200)     /* 2026-12-26 10:00 UTC */

/* ---- histories ---- */

typedef struct {
  double hours, drain;      /* % an hour, down; negative while charging */
  guint  state;
} Stretch;

/* the entries UPower stores for a battery at @level at @start going through @stretches, minute by minute: the level
 * at the end in *@level_end (when not NULL), and the time in *@end */
static GArray *
simulate (const Stretch *stretches, guint n, gint64 start, double level, double *level_end, gint64 *end)
{
  GArray *points = g_array_new (FALSE, FALSE, sizeof (VibeosBatteryPoint));
  gint64 t = start;
  int shown = (int) floor (level);
  VibeosBatteryPoint first = { t, shown, stretches[0].state };
  g_array_append_val (points, first);
  for (guint i = 0; i < n; i++) {
    double from = level;
    for (int minute = 1; minute <= (int) lround (stretches[i].hours * 60); minute++) {
      t += 60;
      /* (from the stretch's start, so that no rounding adds up) */
      level = CLAMP (from - stretches[i].drain * minute / 60, 0, 100);
      if ((int) floor (level + 1e-9) != shown) {
        shown = (int) floor (level + 1e-9);
        VibeosBatteryPoint p = { t, shown, stretches[i].state };
        g_array_append_val (points, p);
      }
    }
  }
  if (level_end)
    *level_end = shown;
  *end = t;
  return points;
}

static void
append (GArray *points, gint64 time, double percent, guint state)
{
  VibeosBatteryPoint p = { time, percent, state };
  g_array_append_val (points, p);
}

static VibeosBatteryEstimate
discharging (double percent, gint64 time_to_empty)
{
  return (VibeosBatteryEstimate) { .present = TRUE, .percent = percent, .state = VIBEOS_BATTERY_DISCHARGING,
                                   .time_to_empty = time_to_empty };
}

/* ---- the history read ---- */

static void
test_parse (void)
{
  GVariantBuilder b;
  g_variant_builder_init (&b, G_VARIANT_TYPE ("a(udu)"));
  /* newest first, as GetHistory answers */
  g_variant_builder_add (&b, "(udu)", 3000, 52.0, VIBEOS_BATTERY_DISCHARGING);
  g_variant_builder_add (&b, "(udu)", 2000, 0.0, VIBEOS_BATTERY_UNKNOWN);
  g_variant_builder_add (&b, "(udu)", 1000, 61.0, VIBEOS_BATTERY_CHARGING);
  g_autoptr (GVariant) list = g_variant_ref_sink (g_variant_builder_end (&b));
  g_autoptr (GVariant) reply = g_variant_ref_sink (g_variant_new ("(@a(udu))", list));

  g_autoptr (GArray) points = vibeos_battery_history_parse (reply);
  g_assert_cmpuint (points->len, ==, 3);
  VibeosBatteryPoint *p = (VibeosBatteryPoint *) points->data;
  g_assert_cmpint (p[0].time, ==, 1000);
  g_assert_cmpfloat (p[0].percent, ==, 61);
  g_assert_cmpuint (p[0].state, ==, VIBEOS_BATTERY_CHARGING);
  g_assert_cmpint (p[1].time, ==, 2000);
  g_assert_cmpuint (p[1].state, ==, VIBEOS_BATTERY_UNKNOWN);
  g_assert_cmpint (p[2].time, ==, 3000);
  g_assert_cmpfloat (p[2].percent, ==, 52);

  /* the list alone too; anything else, or nothing, is no history */
  g_autoptr (GArray) bare = vibeos_battery_history_parse (list);
  g_assert_cmpuint (bare->len, ==, 3);
  g_autoptr (GVariant) other = g_variant_ref_sink (g_variant_new ("(s)", "charge"));
  g_autoptr (GArray) none = vibeos_battery_history_parse (other);
  g_assert_cmpuint (none->len, ==, 0);
  g_autoptr (GArray) null = vibeos_battery_history_parse (NULL);
  g_assert_cmpuint (null->len, ==, 0);
}

/* ---- the drain measured ---- */

static void
test_drain_steady (void)
{
  /* 30 hours at 2 % an hour: the newest 24 of them */
  const Stretch day[] = { { 30, 2, VIBEOS_BATTERY_DISCHARGING } };
  gint64 end;
  double level, drop, seconds;
  g_autoptr (GArray) points = simulate (day, 1, NOW - 30 * HOUR, 100, &level, &end);
  vibeos_battery_history_drain ((VibeosBatteryPoint *) points->data, points->len, end, level,
                                VIBEOS_BATTERY_DISCHARGING, DAY, &drop, &seconds);
  g_assert_cmpfloat_with_epsilon (seconds, DAY, 1);
  g_assert_cmpfloat_with_epsilon (drop / (seconds / HOUR), 2, 0.05);
}

/* a night on the charger is cut out, and the day before it makes up the 24 hours */
static void
test_drain_charging_cut (void)
{
  const Stretch days[] = {
    { 16, 3.75, VIBEOS_BATTERY_DISCHARGING },   /* yesterday: 100 to 40 % */
    { 8, -15, VIBEOS_BATTERY_CHARGING },        /* the night: full in 4 h, then on the charger */
    { 4, 2.5, VIBEOS_BATTERY_DISCHARGING },     /* this morning: 100 to 90 % */
  };
  gint64 end;
  double level, drop, seconds;
  g_autoptr (GArray) points = simulate (days, G_N_ELEMENTS (days), NOW - 28 * HOUR, 100, &level, &end);
  g_assert_cmpfloat (level, ==, 90);
  vibeos_battery_history_drain ((VibeosBatteryPoint *) points->data, points->len, end, level,
                                VIBEOS_BATTERY_DISCHARGING, DAY, &drop, &seconds);
  /* this morning from its first drop (the minute on battery before it, when the newest entry was still the
   * charge's, does not count), and yesterday up to its last drop before the charge (40 %, at 15 h 45 min): 19 h 44
   * min with 69 % gone. With the charge's 8 h in, it would have been the whole 24. */
  g_assert_cmpfloat (seconds / HOUR, >, 19.5);
  g_assert_cmpfloat (seconds / HOUR, <, 20);
  g_assert_cmpfloat_with_epsilon (drop, 69, 0.01);

  /* the same on the charger again two hours later: nothing from the newest entry on, as when it went on the charger
   * is not known */
  double drop2, seconds2;
  gint64 newest = g_array_index (points, VibeosBatteryPoint, points->len - 1).time;
  vibeos_battery_history_drain ((VibeosBatteryPoint *) points->data, points->len, end + 2 * HOUR, level,
                                VIBEOS_BATTERY_CHARGING, DAY, &drop2, &seconds2);
  g_assert_cmpfloat_with_epsilon (seconds2, seconds - (end - newest), 1);
  g_assert_cmpfloat_with_epsilon (drop2, 69, 0.01);
}

/* the newest entry holds until now: a level that has not moved for hours is time on battery too */
static void
test_drain_tail (void)
{
  g_autoptr (GArray) points = g_array_new (FALSE, FALSE, sizeof (VibeosBatteryPoint));
  append (points, NOW - 10 * HOUR, 80, VIBEOS_BATTERY_DISCHARGING);
  append (points, NOW - 6 * HOUR, 79, VIBEOS_BATTERY_DISCHARGING);
  double drop, seconds;
  vibeos_battery_history_drain ((VibeosBatteryPoint *) points->data, points->len, NOW, 79,
                                VIBEOS_BATTERY_DISCHARGING, DAY, &drop, &seconds);
  g_assert_cmpfloat_with_epsilon (seconds, 10 * HOUR, 1);
  g_assert_cmpfloat_with_epsilon (drop, 1, 1e-9);
  /* and down to the level of now, which UPower may not have stored yet */
  vibeos_battery_history_drain ((VibeosBatteryPoint *) points->data, points->len, NOW, 78.5,
                                VIBEOS_BATTERY_DISCHARGING, DAY, &drop, &seconds);
  g_assert_cmpfloat_with_epsilon (drop, 1.5, 1e-9);
}

/* UPower's mark of its start (the phone was off, or upowerd restarted), a level that went up with no entry saying it
 * was charging, an entry from a clock since set back: none of them counts */
static void
test_drain_gaps (void)
{
  g_autoptr (GArray) points = g_array_new (FALSE, FALSE, sizeof (VibeosBatteryPoint));
  append (points, NOW - 20 * HOUR, 90, VIBEOS_BATTERY_DISCHARGING);
  append (points, NOW - 18 * HOUR, 86, VIBEOS_BATTERY_DISCHARGING);     /* counted: 2 h, 4 % */
  append (points, NOW - 12 * HOUR, 0, VIBEOS_BATTERY_UNKNOWN);          /* off until here */
  append (points, NOW - 12 * HOUR + 60, 70, VIBEOS_BATTERY_DISCHARGING);
  append (points, NOW - 11 * HOUR, 69, VIBEOS_BATTERY_DISCHARGING);     /* counted: 1 h less a minute, 1 % */
  append (points, NOW - 8 * HOUR, 75, VIBEOS_BATTERY_DISCHARGING);      /* charged, no entry said so */
  append (points, NOW - 7 * HOUR, 74, VIBEOS_BATTERY_DISCHARGING);      /* counted: 1 h, 1 % */
  append (points, NOW + 2 * HOUR, 99, VIBEOS_BATTERY_DISCHARGING);      /* from a clock that was ahead */
  double drop, seconds;
  vibeos_battery_history_drain ((VibeosBatteryPoint *) points->data, points->len, NOW, 74,
                                VIBEOS_BATTERY_DISCHARGING, DAY, &drop, &seconds);
  g_assert_cmpfloat_with_epsilon (seconds, 4 * HOUR - 60, 1);
  g_assert_cmpfloat_with_epsilon (drop, 6, 1e-9);
}

/* the stretch that reaches past the day counts in part */
static void
test_drain_span (void)
{
  g_autoptr (GArray) points = g_array_new (FALSE, FALSE, sizeof (VibeosBatteryPoint));
  append (points, NOW - 30 * HOUR, 60, VIBEOS_BATTERY_DISCHARGING);
  append (points, NOW - 20 * HOUR, 50, VIBEOS_BATTERY_DISCHARGING);
  double drop, seconds;
  vibeos_battery_history_drain ((VibeosBatteryPoint *) points->data, points->len, NOW, 30,
                                VIBEOS_BATTERY_DISCHARGING, DAY, &drop, &seconds);
  /* 20 h at 1 % an hour, then 4 of the 10 h at 1 % an hour */
  g_assert_cmpfloat_with_epsilon (seconds, DAY, 1);
  g_assert_cmpfloat_with_epsilon (drop, 24, 1e-9);
}

/* ---- asleep ---- */

static void
test_sleep_drain (void)
{
  static const char s10e[] = "samsung,beyond0lte\0samsung,exynos9820";
  static const char surya[] = "xiaomi,surya\0qcom,sm7150";
  static const char nabu[] = "xiaomi,nabu\0qcom,sm8150";
  static const char other[] = "samsung,r8s\0samsung,exynos990";

  /* the S10e's 75 mA: of a new battery's 3100 mAh, of the owner's that holds 2000 now; a gauge's nonsense is not
   * taken */
  g_assert_cmpfloat_with_epsilon (vibeos_battery_sleep_drain_for (s10e, sizeof s10e, 3100), 2.42, 0.01);
  g_assert_cmpfloat_with_epsilon (vibeos_battery_sleep_drain_for (s10e, sizeof s10e, 2000), 3.75, 0.01);
  g_assert_cmpfloat_with_epsilon (vibeos_battery_sleep_drain_for (s10e, sizeof s10e, 0), 2.42, 0.01);
  g_assert_cmpfloat_with_epsilon (vibeos_battery_sleep_drain_for (s10e, sizeof s10e, 400), 2.42, 0.01);
  /* the POCO's 3 % and the Mi Pad's 1 % in 8 h */
  g_assert_cmpfloat_with_epsilon (vibeos_battery_sleep_drain_for (surya, sizeof surya, 0) * 8, 3.1, 0.05);
  g_assert_cmpfloat_with_epsilon (vibeos_battery_sleep_drain_for (nabu, sizeof nabu, 0) * 8, 1.0, 0.05);
  /* a device not measured, and one with no device tree: the cautious default */
  g_assert_cmpfloat (vibeos_battery_sleep_drain_for (other, sizeof other, 4500), ==, 2.0);
  g_assert_cmpfloat (vibeos_battery_sleep_drain_for (NULL, 0, 0), ==, 2.0);
  /* (a list without its last NUL, as a test might hand it) */
  g_assert_cmpfloat_with_epsilon (vibeos_battery_sleep_drain_for (s10e, sizeof s10e - 1, 3100), 2.42, 0.01);
}

/* ---- the estimate ---- */

/* The owner (2026-12-26): "so that 50-60 % is enough for 12-18 hrs, not 3 hrs". With no history yet, at 55 % with
 * UPower's drain of the moment saying 3 h (the screen on, someone using it), on a device with the default drain
 * asleep: 12 to 18 h. */
static void
test_model_owner (void)
{
  double asleep = vibeos_battery_sleep_drain_for (NULL, 0, 0);

  VibeosBatteryEstimate e = discharging (55, 3 * HOUR);
  vibeos_battery_estimate_compute (&e, NULL, 0, NOW, asleep);
  g_assert_cmpfloat (e.weight, ==, 0);
  g_assert_cmpfloat (e.measured_hours, ==, 0);
  g_assert_cmpfloat (e.drain, ==, e.model_drain);
  g_assert_cmpfloat (e.seconds_left / (double) HOUR, >=, 12);
  g_assert_cmpfloat (e.seconds_left / (double) HOUR, <=, 18);

  /* UPower knowing no drain: a phone in use, 15 % an hour */
  e = discharging (55, 0);
  vibeos_battery_estimate_compute (&e, NULL, 0, NOW, asleep);
  g_assert_cmpfloat (e.seconds_left / (double) HOUR, >=, 12);
  g_assert_cmpfloat (e.seconds_left / (double) HOUR, <=, 18);

  /* and at 50 and 60 % */
  for (double percent = 50; percent <= 60; percent += 10) {
    e = discharging (percent, (gint64) (percent / 55 * 3 * HOUR));
    vibeos_battery_estimate_compute (&e, NULL, 0, NOW, asleep);
    g_assert_cmpfloat (e.seconds_left / (double) HOUR, >=, 11);
    g_assert_cmpfloat (e.seconds_left / (double) HOUR, <=, 18);
  }
}

/* the same day measured: 10 hours of an hour's 51 min asleep at 2 % an hour and 9 min awake at UPower's 18.3, from
 * full to 55 %, give the same 12 to 18 h from the history */
static void
test_history_owner (void)
{
  Stretch day[20];
  for (int i = 0; i < 10; i++) {
    day[2 * i] = (Stretch) { 51 / 60.0, 2, VIBEOS_BATTERY_DISCHARGING };
    day[2 * i + 1] = (Stretch) { 9 / 60.0, 55 / 3.0, VIBEOS_BATTERY_DISCHARGING };
  }
  gint64 end;
  double level;
  g_autoptr (GArray) points = simulate (day, G_N_ELEMENTS (day), NOW - 10 * HOUR, 100, &level, &end);
  g_assert_cmpfloat (level, ==, 55);

  VibeosBatteryEstimate e = discharging (level, 3 * HOUR);
  vibeos_battery_estimate_compute (&e, (VibeosBatteryPoint *) points->data, points->len, end,
                                   vibeos_battery_sleep_drain_for (NULL, 0, 0));
  g_assert_cmpfloat_with_epsilon (e.measured_hours, 10, 0.01);
  g_assert_cmpfloat_with_epsilon (e.measured_drain, 4.45, 0.1);
  g_assert_cmpfloat (e.seconds_left / (double) HOUR, >=, 12);
  g_assert_cmpfloat (e.seconds_left / (double) HOUR, <=, 18);
}

/* the history takes over from the model as it grows: half of it at 6 h, all of it from 12 h */
static void
test_blend (void)
{
  const Stretch steady[] = { { 18, 1, VIBEOS_BATTERY_DISCHARGING } };
  gint64 end;
  double level;
  g_autoptr (GArray) points = simulate (steady, 1, NOW - 18 * HOUR, 100, &level, &end);
  VibeosBatteryPoint *p = (VibeosBatteryPoint *) points->data;

  /* no hours on battery yet: the model alone (asleep 2, awake 15: 3.95 % an hour) */
  VibeosBatteryEstimate e = discharging (100, 0);
  vibeos_battery_estimate_compute (&e, p, 1, NOW - 18 * HOUR, 2.0);
  g_assert_cmpfloat_with_epsilon (e.model_drain, 3.95, 1e-9);
  g_assert_cmpfloat_with_epsilon (e.drain, 3.95, 1e-9);

  /* 6 h, at 1 % an hour: half and half */
  guint six = 0;
  while (six < points->len && p[six].time <= NOW - 12 * HOUR)
    six++;
  e = discharging (p[six - 1].percent, 0);
  vibeos_battery_estimate_compute (&e, p, six, NOW - 12 * HOUR, 2.0);
  g_assert_cmpfloat_with_epsilon (e.measured_hours, 6, 0.02);
  g_assert_cmpfloat_with_epsilon (e.weight, 0.5, 0.01);
  g_assert_cmpfloat_with_epsilon (e.drain, 0.5 * 1 + 0.5 * 3.95, 0.02);

  /* 18 h: the history alone */
  e = discharging (level, 0);
  vibeos_battery_estimate_compute (&e, p, points->len, end, 2.0);
  g_assert_cmpfloat (e.weight, ==, 1);
  g_assert_cmpfloat_with_epsilon (e.drain, 1, 0.01);
  g_assert_cmpfloat_with_epsilon (e.seconds_left, level * HOUR, 0.01 * level * HOUR);
}

/* a tablet whose level has not moved in a day is measured as under a percent in it, and lasts a month at most */
static void
test_still (void)
{
  g_autoptr (GArray) points = g_array_new (FALSE, FALSE, sizeof (VibeosBatteryPoint));
  append (points, NOW - 30 * HOUR, 90, VIBEOS_BATTERY_DISCHARGING);
  VibeosBatteryEstimate e = discharging (90, 20 * HOUR);
  vibeos_battery_estimate_compute (&e, (VibeosBatteryPoint *) points->data, points->len, NOW, 0.13);
  g_assert_cmpfloat (e.weight, ==, 1);
  g_assert_cmpfloat_with_epsilon (e.measured_drain, 1.0 / 24, 1e-9);
  g_assert_cmpint (e.seconds_left, ==, 30 * DAY);
}

/* no time left while charging, full, empty or at nothing */
static void
test_not_discharging (void)
{
  static const guint states[] = { VIBEOS_BATTERY_CHARGING, VIBEOS_BATTERY_FULL, VIBEOS_BATTERY_EMPTY,
                                  VIBEOS_BATTERY_PENDING_CHARGE, VIBEOS_BATTERY_UNKNOWN };
  for (guint i = 0; i < G_N_ELEMENTS (states); i++) {
    VibeosBatteryEstimate e = { .present = TRUE, .percent = 60, .state = states[i], .time_to_full = HOUR };
    vibeos_battery_estimate_compute (&e, NULL, 0, NOW, 2.0);
    g_assert_cmpint (e.seconds_left, ==, 0);
  }
  VibeosBatteryEstimate e = discharging (0, 0);
  vibeos_battery_estimate_compute (&e, NULL, 0, NOW, 2.0);
  g_assert_cmpint (e.seconds_left, ==, 0);
}

/* ---- in words ---- */

static void
test_round (void)
{
  g_assert_cmpint (vibeos_battery_round (-5), ==, 0);
  g_assert_cmpint (vibeos_battery_round (10 * 60), ==, 10 * 60);
  g_assert_cmpint (vibeos_battery_round (22 * 60), ==, 15 * 60);
  g_assert_cmpint (vibeos_battery_round (23 * 60), ==, 30 * 60);
  g_assert_cmpint (vibeos_battery_round (2 * HOUR + 50 * 60), ==, 2 * HOUR + 45 * 60);
  g_assert_cmpint (vibeos_battery_round (2 * HOUR + 53 * 60), ==, 3 * HOUR);
  g_assert_cmpint (vibeos_battery_round (14 * HOUR + 29 * 60), ==, 14 * HOUR);
  g_assert_cmpint (vibeos_battery_round (14 * HOUR + 31 * 60), ==, 15 * HOUR);
  g_assert_cmpint (vibeos_battery_round (28 * HOUR + 10 * 60), ==, 28 * HOUR);
  g_assert_cmpint (vibeos_battery_round (3 * DAY + 77), ==, 3 * DAY + 77);
}

static void
check_duration (gint64 seconds, const char *expected)
{
  g_autofree char *text = vibeos_battery_format_duration (seconds);
  g_assert_cmpstr (text, ==, expected);
}

static void
test_duration (void)
{
  check_duration (0, NULL);
  check_duration (8 * 60, "Less than 15 min");
  check_duration (40 * 60, "45 min");
  check_duration (HOUR + 50, "1 h");
  check_duration (2 * HOUR + 25 * 60, "2 h 30 min");
  check_duration (15 * HOUR + 20 * 60, "15 h");
  check_duration (23 * HOUR + 40 * 60, "1 day");
  check_duration (28 * HOUR + 5 * 60, "1 day 4 h");
  check_duration (47 * HOUR + 40 * 60, "More than 2 days");
  check_duration (5 * DAY, "More than 2 days");
}

static void
check_left (GDateTime *now, gint64 seconds, const char *expected)
{
  g_autofree char *text = vibeos_battery_format_left (seconds, now);
  g_assert_cmpstr (text, ==, expected);
}

static void
test_left (void)
{
  g_autoptr (GTimeZone) berlin = g_time_zone_new_identifier ("Europe/Berlin");
  g_autoptr (GDateTime) morning = g_date_time_new (berlin, 2026, 12, 26, 10, 0, 0);
  g_autoptr (GDateTime) late = g_date_time_new (berlin, 2026, 12, 26, 23, 55, 0);

  check_left (morning, 0, NULL);
  check_left (morning, 10 * 60, "Less than 15 min left");
  /* to the quarter hour, on the clock: today, tomorrow */
  check_left (morning, 4 * HOUR + 26 * 60, "Until about 14:30");
  check_left (morning, 4 * HOUR + 20 * 60, "Until about 14:15");
  check_left (morning, 18 * HOUR + 3 * 60, "Until about 04:00 tomorrow");
  check_left (late, 23 * HOUR + 50 * 60, "Until about 23:45 tomorrow");
  /* a day and more */
  check_left (morning, 28 * HOUR + 10 * 60, "About 1 day 4 h left");
  check_left (morning, 24 * HOUR + 20 * 60, "About 1 day left");
  /* just under a day from 23:55 rounds to the midnight after tomorrow: a day */
  check_left (late, DAY - 60, "About 1 day left");
  check_left (morning, 50 * HOUR, "More than 2 days left");
}

/* ---- from UPower ----
 *
 * A stand-in for upowerd on a bus of the test's own, as the system bus, in a thread of its own (the estimate's calls
 * wait for their answers): the DisplayDevice, a mains supply and the battery, whose history is 20 h at 2 % an hour,
 * newest first as GetHistory answers. */

static const char UPOWER_XML[] =
  "<node>"
  " <interface name='org.freedesktop.UPower'>"
  "  <method name='EnumerateDevices'><arg type='ao' direction='out'/></method>"
  " </interface>"
  " <interface name='org.freedesktop.UPower.Device'>"
  "  <method name='GetHistory'><arg type='s' direction='in'/><arg type='u' direction='in'/>"
  "   <arg type='u' direction='in'/><arg type='a(udu)' direction='out'/></method>"
  "  <property name='Type' type='u' access='read'/>"
  "  <property name='PowerSupply' type='b' access='read'/>"
  "  <property name='HasHistory' type='b' access='read'/>"
  "  <property name='IsPresent' type='b' access='read'/>"
  "  <property name='Percentage' type='d' access='read'/>"
  "  <property name='State' type='u' access='read'/>"
  "  <property name='TimeToEmpty' type='x' access='read'/>"
  "  <property name='TimeToFull' type='x' access='read'/>"
  " </interface>"
  "</node>";

#define DEVICES "/org/freedesktop/UPower/devices/"

typedef struct {
  char         *address;
  GMainLoop    *loop;
  GMutex        lock;
  GCond         ready;
  gboolean      up;
  char         *history_type;     /* what GetHistory was asked for, and of which device */
  char         *history_device;
  guint         history_span;
} Upower;

static void
upower_call (GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *method,
             GVariant *args, GDBusMethodInvocation *invocation, gpointer data)
{
  Upower *u = data;
  if (!g_strcmp0 (method, "EnumerateDevices")) {
    const char *devices[] = { DEVICES "line_power_ac", DEVICES "battery_battery", NULL };
    g_dbus_method_invocation_return_value (invocation, g_variant_new ("(^ao)", devices));
    return;
  }
  /* GetHistory: 20 h at 2 % an hour down to 55 %, newest first */
  guint resolution;
  g_mutex_lock (&u->lock);
  g_variant_get (args, "(suu)", &u->history_type, &u->history_span, &resolution);
  u->history_device = g_strdup (path);
  g_mutex_unlock (&u->lock);
  GVariantBuilder b;
  g_variant_builder_init (&b, G_VARIANT_TYPE ("a(udu)"));
  guint32 now = (guint32) (g_get_real_time () / G_USEC_PER_SEC);
  for (int i = 0; i <= 40; i++)
    g_variant_builder_add (&b, "(udu)", now - 1800 * i, 55.0 + i, VIBEOS_BATTERY_DISCHARGING);
  g_dbus_method_invocation_return_value (invocation, g_variant_new ("(a(udu))", &b));
}

static GVariant *
upower_property (GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *name,
                 GError **error, gpointer data)
{
  gboolean ac = g_str_has_suffix (path, "line_power_ac"), display = g_str_has_suffix (path, "DisplayDevice");
  if (!strcmp (name, "Type"))
    return g_variant_new_uint32 (ac ? 1 : 2);
  if (!strcmp (name, "PowerSupply") || !strcmp (name, "IsPresent"))
    return g_variant_new_boolean (TRUE);
  if (!strcmp (name, "HasHistory"))
    return g_variant_new_boolean (!display);
  if (!strcmp (name, "Percentage"))
    return g_variant_new_double (ac ? 0 : 55);
  if (!strcmp (name, "State"))
    return g_variant_new_uint32 (ac ? 0 : VIBEOS_BATTERY_DISCHARGING);
  if (!strcmp (name, "TimeToEmpty"))
    return g_variant_new_int64 (ac ? 0 : 3 * HOUR);
  return g_variant_new_int64 (0);
}

static void
upower_named (GDBusConnection *c, const char *name, gpointer data)
{
  Upower *u = data;
  g_mutex_lock (&u->lock);
  u->up = TRUE;
  g_cond_signal (&u->ready);
  g_mutex_unlock (&u->lock);
}

static gpointer
upower_thread (gpointer data)
{
  Upower *u = data;
  g_autoptr (GMainContext) context = g_main_context_new ();
  g_main_context_push_thread_default (context);
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusConnection) c = g_dbus_connection_new_for_address_sync (
    u->address, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION, NULL,
    NULL, &error);
  g_assert_no_error (error);
  g_autoptr (GDBusNodeInfo) node = g_dbus_node_info_new_for_xml (UPOWER_XML, &error);
  g_assert_no_error (error);
  static const GDBusInterfaceVTable vtable = { upower_call, upower_property, NULL };
  g_dbus_connection_register_object (c, "/org/freedesktop/UPower", node->interfaces[0], &vtable, u, NULL, &error);
  g_assert_no_error (error);
  static const char *const devices[] = { "DisplayDevice", "line_power_ac", "battery_battery" };
  for (guint i = 0; i < G_N_ELEMENTS (devices); i++) {
    g_autofree char *path = g_strconcat (DEVICES, devices[i], NULL);
    g_dbus_connection_register_object (c, path, node->interfaces[1], &vtable, u, NULL, &error);
    g_assert_no_error (error);
  }
  guint id = g_bus_own_name_on_connection (c, "org.freedesktop.UPower", G_BUS_NAME_OWNER_FLAGS_NONE, upower_named,
                                           NULL, u, NULL);
  u->loop = g_main_loop_new (context, FALSE);
  g_main_loop_run (u->loop);
  g_bus_unown_name (id);
  g_main_loop_unref (u->loop);
  g_main_context_pop_thread_default (context);
  return NULL;
}

static gboolean
quit (gpointer loop)
{
  g_main_loop_quit (loop);
  return G_SOURCE_REMOVE;
}

typedef struct {
  GMainLoop            *loop;
  VibeosBatteryEstimate estimate;
  gboolean              known;
} Waiting;

static void
estimated (GObject *source, GAsyncResult *result, gpointer data)
{
  Waiting *w = data;
  w->known = vibeos_battery_estimate_finish (result, &w->estimate, NULL);
  g_main_loop_quit (w->loop);
}

static void
test_upower (void)
{
  g_autofree char *daemon = g_find_program_in_path ("dbus-daemon");
  if (!daemon) {
    g_test_skip ("no dbus-daemon");
    return;
  }
  g_autoptr (GTestDBus) bus = g_test_dbus_new (G_TEST_DBUS_NONE);
  g_test_dbus_up (bus);
  Upower u = { .address = g_strdup (g_test_dbus_get_bus_address (bus)) };
  g_setenv ("DBUS_SYSTEM_BUS_ADDRESS", u.address, TRUE);
  g_mutex_init (&u.lock);
  g_cond_init (&u.ready);
  GThread *thread = g_thread_new ("upower", upower_thread, &u);
  g_mutex_lock (&u.lock);
  while (!u.up)
    g_cond_wait (&u.ready, &u.lock);
  g_mutex_unlock (&u.lock);

  /* the battery's history, of UPower's whole week; 20 h of it is the measure alone */
  VibeosBatteryEstimate e;
  g_autoptr (GError) error = NULL;
  g_assert_true (vibeos_battery_estimate_sync (&e, NULL, &error));
  g_assert_no_error (error);
  g_assert_true (e.present);
  g_assert_cmpfloat (e.percent, ==, 55);
  g_assert_cmpint (e.time_to_empty, ==, 3 * HOUR);
  g_assert_cmpstr (u.history_type, ==, "charge");
  g_assert_cmpstr (u.history_device, ==, DEVICES "battery_battery");
  g_assert_cmpuint (u.history_span, ==, 7 * DAY);
  g_assert_cmpfloat_with_epsilon (e.measured_hours, 20, 0.01);
  g_assert_cmpfloat_with_epsilon (e.measured_drain, 2, 0.01);
  g_assert_cmpfloat (e.weight, ==, 1);
  g_assert_cmpfloat_with_epsilon (e.seconds_left / (double) HOUR, 27.5, 0.1);

  /* the same in a thread of GIO's */
  Waiting w = { .loop = g_main_loop_new (NULL, FALSE) };
  vibeos_battery_estimate_async (NULL, estimated, &w);
  g_main_loop_run (w.loop);
  g_main_loop_unref (w.loop);
  g_assert_true (w.known);
  g_assert_cmpint (w.estimate.seconds_left, ==, e.seconds_left);

  /* UPower gone: no estimate, and an error saying why */
  g_main_context_invoke (g_main_loop_get_context (u.loop), quit, u.loop);
  g_thread_join (thread);
  g_clear_error (&error);
  g_assert_false (vibeos_battery_estimate_sync (&e, NULL, &error));
  g_assert_nonnull (error);
  g_free (u.history_type);
  g_free (u.history_device);
  g_free (u.address);
  /* (the system bus's connection, GIO's own, would end the program as the test's bus goes) */
  g_autoptr (GDBusConnection) system = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, NULL);
  if (system)
    g_dbus_connection_set_exit_on_close (system, FALSE);
  g_test_dbus_down (bus);
}

int
main (int argc, char **argv)
{
  /* English, in no translation; 24 hours (the test schemas' clock-format) */
  g_setenv ("LANG", "en_US.UTF-8", TRUE);
  g_unsetenv ("LANGUAGE");
  g_unsetenv ("LC_ALL");
  g_unsetenv ("LC_MESSAGES");
  g_unsetenv ("LC_TIME");
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/battery/parse", test_parse);
  g_test_add_func ("/battery/drain/steady", test_drain_steady);
  g_test_add_func ("/battery/drain/charging-cut", test_drain_charging_cut);
  g_test_add_func ("/battery/drain/tail", test_drain_tail);
  g_test_add_func ("/battery/drain/gaps", test_drain_gaps);
  g_test_add_func ("/battery/drain/span", test_drain_span);
  g_test_add_func ("/battery/sleep-drain", test_sleep_drain);
  g_test_add_func ("/battery/estimate/model-owner", test_model_owner);
  g_test_add_func ("/battery/estimate/history-owner", test_history_owner);
  g_test_add_func ("/battery/estimate/blend", test_blend);
  g_test_add_func ("/battery/estimate/still", test_still);
  g_test_add_func ("/battery/estimate/not-discharging", test_not_discharging);
  g_test_add_func ("/battery/words/round", test_round);
  g_test_add_func ("/battery/words/duration", test_duration);
  g_test_add_func ("/battery/words/left", test_left);
  g_test_add_func ("/battery/upower", test_upower);
  return g_test_run ();
}
