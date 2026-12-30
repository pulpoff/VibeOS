/* Load's settings file (load-prefs.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-prefs.h"
#include "load-procs.h"

#include <errno.h>
#include <glib/gstdio.h>

#define GROUP "Load"

static const int intervals[LOAD_N_INTERVALS] = { 1, 2, 3, 5 };

int
load_prefs_interval_at (int index)
{
  return intervals[CLAMP (index, 0, LOAD_N_INTERVALS - 1)];
}

void
load_prefs_defaults (LoadPrefs *prefs)
{
  *prefs = (LoadPrefs) {
    .tab = 0,
    .show = LOAD_SHOW_MINE,
    .sort = LOAD_SORT_CPU,
    .descending = TRUE,
    .divide = TRUE,
    .interval = 3,
    .show_all_fs = FALSE,
  };
}

char *
load_prefs_path (void)
{
  return g_build_filename (g_get_user_config_dir (), "vibeos-load", "settings.ini", NULL);
}

static int
get_int (GKeyFile *file, const char *key, int fallback, int lo, int hi)
{
  g_autoptr(GError) error = NULL;
  int v = g_key_file_get_integer (file, GROUP, key, &error);

  return error || v < lo || v > hi ? fallback : v;
}

static gboolean
get_bool (GKeyFile *file, const char *key, gboolean fallback)
{
  g_autoptr(GError) error = NULL;
  gboolean v = g_key_file_get_boolean (file, GROUP, key, &error);

  return error ? fallback : v;
}

void
load_prefs_load (LoadPrefs *prefs, const char *path)
{
  g_autoptr(GKeyFile) file = g_key_file_new ();
  gboolean known = FALSE;

  load_prefs_defaults (prefs);
  if (!path || !g_key_file_load_from_file (file, path, G_KEY_FILE_NONE, NULL))
    return;
  prefs->tab = get_int (file, "tab", prefs->tab, 0, 2);
  prefs->show = get_int (file, "show", prefs->show, LOAD_SHOW_MINE, LOAD_SHOW_ACTIVE);
  prefs->sort = get_int (file, "sort", prefs->sort, 0, LOAD_N_SORTS - 1);
  prefs->descending = get_bool (file, "descending", prefs->descending);
  prefs->divide = get_bool (file, "divide", prefs->divide);
  prefs->interval = get_int (file, "interval", prefs->interval, 1, 60);
  for (int i = 0; i < LOAD_N_INTERVALS; i++)
    known |= intervals[i] == prefs->interval;
  if (!known)
    prefs->interval = 3;
  prefs->show_all_fs = get_bool (file, "show-all-fs", prefs->show_all_fs);
  prefs->col_user = get_bool (file, "column-user", FALSE);
  prefs->col_status = get_bool (file, "column-status", FALSE);
  prefs->col_cpu_time = get_bool (file, "column-cpu-time", FALSE);
  prefs->col_priority = get_bool (file, "column-priority", FALSE);
}

gboolean
load_prefs_save (const LoadPrefs *prefs, const char *path, GError **error)
{
  g_autoptr(GKeyFile) file = g_key_file_new ();
  g_autofree char *dir = g_path_get_dirname (path);

  g_key_file_set_integer (file, GROUP, "tab", prefs->tab);
  g_key_file_set_integer (file, GROUP, "show", prefs->show);
  g_key_file_set_integer (file, GROUP, "sort", prefs->sort);
  g_key_file_set_boolean (file, GROUP, "descending", prefs->descending);
  g_key_file_set_boolean (file, GROUP, "divide", prefs->divide);
  g_key_file_set_integer (file, GROUP, "interval", prefs->interval);
  g_key_file_set_boolean (file, GROUP, "show-all-fs", prefs->show_all_fs);
  g_key_file_set_boolean (file, GROUP, "column-user", prefs->col_user);
  g_key_file_set_boolean (file, GROUP, "column-status", prefs->col_status);
  g_key_file_set_boolean (file, GROUP, "column-cpu-time", prefs->col_cpu_time);
  g_key_file_set_boolean (file, GROUP, "column-priority", prefs->col_priority);
  if (g_mkdir_with_parents (dir, 0700) != 0)
    {
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s: %s", dir, g_strerror (errno));
      return FALSE;
    }
  /* (written to a temporary file, then renamed over the old one) */
  return g_key_file_save_to_file (file, path, error);
}
