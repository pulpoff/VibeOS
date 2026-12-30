/* Sensors that take their time (info-live.h): a named pipe stands in for one that says nothing until it is written
 * to */
#include "info-live.h"
#include "info-sysfs.h"
#include "info-tabs.h"

#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <linux/io_uring.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static char *root;
static InfoState *state;

static char *
zone (const char *name, const char *file)
{
  g_autofree char *dir = g_build_filename (root, "sys/class/thermal", name, NULL);

  g_mkdir_with_parents (dir, 0755);
  return g_build_filename (dir, file, NULL);
}

static void
put (const char *name, const char *file, const char *text)
{
  g_autofree char *path = zone (name, file);

  g_assert_true (g_file_set_contents (path, text, -1, NULL));
}

static const char *
shown (InfoTable *t, const char *id)
{
  const InfoItem *item = info_table_find (t, id);

  g_assert_nonnull (item);
  return item->value;
}

static InfoTable *
fill (void)
{
  static const InfoPrefs prefs = { 0 };
  static const InfoEnv env = { 0 };

  return info_tab_thermal (state, &prefs, &env);
}

static gboolean
have_io_uring (void)
{
  struct io_uring_params p = { 0 };
  int fd = syscall (__NR_io_uring_setup, 1, &p);

  if (fd < 0)
    return FALSE;
  close (fd);
  return TRUE;
}

static void
test_slow (void)
{
  g_autofree char *slow = NULL;
  g_autoptr(InfoTable) first = NULL, second = NULL, third = NULL, fourth = NULL;
  gint64 start;
  int pipe;

  if (!have_io_uring ())
    {
      g_test_skip ("no io_uring here");
      return;
    }
  put ("thermal_zone0", "type", "cpu0-thermal\n");
  put ("thermal_zone0", "temp", "40000\n");
  put ("thermal_zone1", "type", "wifi\n");
  slow = zone ("thermal_zone1", "temp");
  g_assert_cmpint (mkfifo (slow, 0644), ==, 0);
  pipe = open (slow, O_RDWR | O_CLOEXEC);
  g_assert_cmpint (pipe, >=, 0);

  /* the page does not wait for the one that says nothing, and shows the other */
  info_live_set_patience (300);
  first = fill ();
  g_assert_cmpstr (shown (first, "tz.0"), ==, "40.0 °C");
  g_assert_cmpstr (shown (first, "tz.1"), ==, info_not_available ());

  /* from then on it takes no time at all, however long the page would wait for the others */
  info_live_set_patience (60 * 1000);
  put ("thermal_zone0", "temp", "41000\n");
  start = g_get_monotonic_time ();
  second = fill ();
  g_assert_cmpint (g_get_monotonic_time () - start, <, 30 * G_USEC_PER_SEC);
  g_assert_cmpstr (shown (second, "tz.0"), ==, "41.0 °C");
  g_assert_cmpstr (shown (second, "tz.1"), ==, info_not_available ());

  /* its answer shows at a refresh after it came */
  g_assert_cmpint (write (pipe, "51000\n", 6), ==, 6);
  for (int i = 0; i < 1000 && !third; i++)
    {
      g_usleep (10 * 1000);
      third = fill ();
      if (g_strcmp0 (shown (third, "tz.1"), "51.0 °C"))
        g_clear_pointer (&third, info_table_free);
    }
  g_assert_nonnull (third);

  /* late, and then no answer: not asked again, though it would have one. (The read has to be out before the pipe's
   * other end closes: opening a pipe without one would wait for it.) */
  fourth = fill ();
  g_clear_pointer (&fourth, info_table_free);
  close (pipe);
  for (int i = 0; i < 1000 && !fourth; i++)
    {
      g_usleep (10 * 1000);
      fourth = fill ();
      if (g_strcmp0 (shown (fourth, "tz.1"), info_not_available ()))
        g_clear_pointer (&fourth, info_table_free);
    }
  g_assert_nonnull (fourth);
  g_remove (slow);
  put ("thermal_zone1", "temp", "52000\n");
  g_clear_pointer (&fourth, info_table_free);
  fourth = fill ();
  g_assert_cmpstr (shown (fourth, "tz.0"), ==, "41.0 °C");
  g_assert_cmpstr (shown (fourth, "tz.1"), ==, info_not_available ());
}

/* a sensor that is off fails at once: it is asked again, and shows when it is back */
static void
test_back (void)
{
  g_autoptr(InfoTable) off = NULL, on = NULL;
  g_autofree char *path = NULL;

  info_live_set_patience (60 * 1000);
  put ("thermal_zone2", "type", "modem\n");
  off = fill ();
  g_assert_cmpstr (shown (off, "tz.2"), ==, info_not_available ());
  put ("thermal_zone2", "temp", "-5000\n");
  on = fill ();
  g_assert_cmpstr (shown (on, "tz.2"), ==, "-5.0 °C");
  path = zone ("thermal_zone2", "temp");
  g_remove (path);
  g_clear_pointer (&on, info_table_free);
  on = fill ();
  g_assert_cmpstr (shown (on, "tz.2"), ==, info_not_available ());
}

/* a hardware monitor that comes and one that goes, between two refreshes */
static void
test_monitors (void)
{
  g_autoptr(InfoTable) one = NULL, two = NULL, none = NULL;
  g_autofree char *dir = g_build_filename (root, "sys/class/hwmon", NULL), *away = g_strconcat (dir, ".away", NULL);
  g_autofree char *a = g_build_filename (dir, "hwmon3", NULL), *b = g_build_filename (dir, "hwmon4", NULL);
  g_autofree char *a_name = g_build_filename (a, "name", NULL), *a_temp = g_build_filename (a, "temp1_input", NULL);
  g_autofree char *b_name = g_build_filename (b, "name", NULL), *b_fan = g_build_filename (b, "fan1_input", NULL);

  info_live_set_patience (60 * 1000);
  g_mkdir_with_parents (a, 0755);
  g_assert_true (g_file_set_contents (a_name, "nvme\n", -1, NULL));
  g_assert_true (g_file_set_contents (a_temp, "39000\n", -1, NULL));
  one = fill ();
  g_assert_cmpstr (shown (one, "hwmon.hwmon3.temp1"), ==, "39.0 °C");
  g_assert_null (info_table_find (one, "hwmon.hwmon4.fan1"));
  g_mkdir_with_parents (b, 0755);
  g_assert_true (g_file_set_contents (b_name, "dell\n", -1, NULL));
  g_assert_true (g_file_set_contents (b_fan, "1200\n", -1, NULL));
  two = fill ();
  g_assert_cmpstr (shown (two, "hwmon.hwmon3.temp1"), ==, "39.0 °C");
  g_assert_cmpstr (shown (two, "hwmon.hwmon4.fan1"), ==, "1200 RPM");
  g_assert_cmpint (g_rename (dir, away), ==, 0);
  none = fill ();
  g_assert_null (info_table_find (none, "hwmon"));
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  root = g_dir_make_tmp ("info-live-XXXXXX", NULL);
  g_assert_nonnull (root);
  info_root_set (root);
  state = info_state_new ();
  g_test_add_func ("/info-live/slow", test_slow);
  g_test_add_func ("/info-live/back", test_back);
  g_test_add_func ("/info-live/monitors", test_monitors);
  return g_test_run ();
}
