/* Load's settings file (load-prefs.h) */
#include "load-prefs.h"
#include "load-procs.h"

#include <glib/gstdio.h>

static void
test_defaults (void)
{
  LoadPrefs p;

  load_prefs_load (&p, "/nonexistent/settings.ini");
  /* GNOME System Monitor's: Resources, the user's own processes by CPU, divided by the cores, every 3 seconds */
  g_assert_cmpint (p.tab, ==, 0);
  g_assert_cmpint (p.show, ==, LOAD_SHOW_MINE);
  g_assert_cmpint (p.sort, ==, LOAD_SORT_CPU);
  g_assert_true (p.descending);
  g_assert_true (p.divide);
  g_assert_cmpint (p.interval, ==, 3);
  g_assert_false (p.show_all_fs);
  g_assert_false (p.col_user || p.col_status || p.col_cpu_time || p.col_priority);
  g_assert_cmpint (load_prefs_interval_at (0), ==, 1);
  g_assert_cmpint (load_prefs_interval_at (3), ==, 5);
  g_assert_cmpint (load_prefs_interval_at (9), ==, 5);
}

static void
test_round_trip (void)
{
  g_autofree char *dir = g_dir_make_tmp ("load-prefs-XXXXXX", NULL);
  g_autofree char *path = g_build_filename (dir, "sub", "settings.ini", NULL);
  g_autofree char *sub = g_path_get_dirname (path);
  g_autoptr(GError) error = NULL;
  LoadPrefs p, q;

  load_prefs_defaults (&p);
  p.tab = 2;
  p.show = LOAD_SHOW_ALL;
  p.sort = LOAD_SORT_NAME;
  p.descending = FALSE;
  p.divide = FALSE;
  p.interval = 5;
  p.show_all_fs = TRUE;
  p.col_user = p.col_priority = TRUE;
  g_assert_true (load_prefs_save (&p, path, &error));
  g_assert_no_error (error);
  load_prefs_load (&q, path);
  g_assert_cmpint (q.tab, ==, 2);
  g_assert_cmpint (q.show, ==, LOAD_SHOW_ALL);
  g_assert_cmpint (q.sort, ==, LOAD_SORT_NAME);
  g_assert_false (q.descending);
  g_assert_false (q.divide);
  g_assert_cmpint (q.interval, ==, 5);
  g_assert_true (q.show_all_fs);
  g_assert_true (q.col_user && q.col_priority);
  g_assert_false (q.col_status || q.col_cpu_time);

  /* values it does not know: the defaults for them */
  g_assert_true (g_file_set_contents (path, "[Load]\ntab=7\nshow=x\nsort=-1\ninterval=4\ndivide=maybe\n", -1, NULL));
  load_prefs_load (&q, path);
  g_assert_cmpint (q.tab, ==, 0);
  g_assert_cmpint (q.show, ==, LOAD_SHOW_MINE);
  g_assert_cmpint (q.sort, ==, LOAD_SORT_CPU);
  g_assert_cmpint (q.interval, ==, 3);
  g_assert_true (q.divide);
  g_assert_cmpint (g_unlink (path), ==, 0);
  g_assert_cmpint (g_rmdir (sub), ==, 0);
  g_assert_cmpint (g_rmdir (dir), ==, 0);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/load-prefs/defaults", test_defaults);
  g_test_add_func ("/load-prefs/round-trip", test_round_trip);
  return g_test_run ();
}
