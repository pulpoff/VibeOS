/* Load's numbers in words (load-format.h), in English */
#include "load-format.h"

#include <math.h>

static void
check (char *text, const char *expected)
{
  g_assert_cmpstr (text, ==, expected);
  g_free (text);
}

/* (GLib puts a no-break space between a size's number and its unit) */
#define NBSP "\302\240"

static void
test_sizes (void)
{
  check (load_format_size (0), "0 bytes");
  check (load_format_size (1500), "1.5" NBSP "kB");
  check (load_format_size (2100000000), "2.1" NBSP "GB");
  check (load_format_rate (12300), "12.3" NBSP "kB/s");
  check (load_format_rate (NAN), "");
  check (load_format_rate (-5), "0 bytes/s");
  check (load_format_percent (12.345), "12.3%");
  check (load_format_percent (NAN), "–");
  check (load_format_cpu (0.04), "0.0");
  check (load_format_cpu (NAN), "–");
}

static void
test_durations (void)
{
  /* GNOME's: minutes, seconds and hundredths; then hours; days; weeks */
  check (load_format_duration (0, 100), "0:00.00");
  check (load_format_duration (6235, 100), "1:02.35");
  check (load_format_duration (375500, 100), "1:02:35");
  check (load_format_duration (100ull * 3600 * 27, 100), "1d03h");
  check (load_format_duration (100ull * 86400 * 9, 100), "1w2d");
  /* another clock: 250 ticks a second */
  check (load_format_duration (250, 250), "0:01.00");
}

static void
test_clock (void)
{
  check (load_format_clock (1950000), "1.95 GHz");
  check (load_format_clock (576000), "576 MHz");
  check (load_format_clock (-1), "");
}

static void
test_names (void)
{
  g_assert_cmpstr (load_status_name ('R'), ==, "Running");
  g_assert_cmpstr (load_status_name ('S'), ==, "Sleeping");
  g_assert_cmpstr (load_status_name ('I'), ==, "Sleeping");
  g_assert_cmpstr (load_status_name ('D'), ==, "Uninterruptible");
  g_assert_cmpstr (load_status_name ('T'), ==, "Stopped");
  g_assert_cmpstr (load_status_name ('t'), ==, "Stopped");
  g_assert_cmpstr (load_status_name ('Z'), ==, "Zombie");
  /* GNOME's bands */
  g_assert_cmpstr (load_priority_name (-20), ==, "Very high");
  g_assert_cmpstr (load_priority_name (-8), ==, "Very high");
  g_assert_cmpstr (load_priority_name (-7), ==, "High");
  g_assert_cmpstr (load_priority_name (-3), ==, "High");
  g_assert_cmpstr (load_priority_name (-2), ==, "Normal");
  g_assert_cmpstr (load_priority_name (2), ==, "Normal");
  g_assert_cmpstr (load_priority_name (3), ==, "Low");
  g_assert_cmpstr (load_priority_name (6), ==, "Low");
  g_assert_cmpstr (load_priority_name (7), ==, "Very low");
  g_assert_cmpstr (load_priority_name (19), ==, "Very low");
  g_assert_cmpint (load_priority_nice (0), ==, -20);
  g_assert_cmpint (load_priority_nice (1), ==, -5);
  g_assert_cmpint (load_priority_nice (2), ==, 0);
  g_assert_cmpint (load_priority_nice (3), ==, 5);
  g_assert_cmpint (load_priority_nice (4), ==, 19);
  /* each priority's nice value is in its own band */
  for (int i = 0; i < LOAD_N_PRIORITIES; i++)
    g_assert_cmpstr (load_priority_name (load_priority_nice (i)), ==, load_priority_label (i));
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/load-format/sizes", test_sizes);
  g_test_add_func ("/load-format/durations", test_durations);
  g_test_add_func ("/load-format/clock", test_clock);
  g_test_add_func ("/load-format/names", test_names);
  return g_test_run ();
}
