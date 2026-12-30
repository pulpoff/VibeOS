/* load-prefs: Load's settings and what it remembers between runs, in a key file of its own
 * (~/.config/vibeos-load/settings.ini), with GNOME System Monitor's defaults. */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef struct {
  int      tab;                 /* the tab it was left on: 0 Resources (GNOME's default), 1 Processes, 2 File Systems */
  int      show;                /* LoadShow: whose processes (GNOME's default: the user's own) */
  int      sort;                /* LoadSort (GNOME's default: CPU, the busiest first) */
  gboolean descending;
  gboolean divide;              /* divide a process's CPU by the number of cores (GNOME's Solaris mode, on) */
  int      interval;            /* seconds between the process list's updates: 1, 2, 3 (GNOME's) or 5 */
  gboolean show_all_fs;         /* every file system, the kernel's own too (off) */
  gboolean col_user, col_status, col_cpu_time, col_priority;   /* the list's columns beyond the four (off) */
} LoadPrefs;

#define LOAD_N_INTERVALS 4
int      load_prefs_interval_at (int index);

void     load_prefs_defaults (LoadPrefs *prefs);
/* the file's path */
char    *load_prefs_path     (void);
/* what the file says, the defaults for anything it lacks or gets wrong (or no file) */
void     load_prefs_load     (LoadPrefs *prefs, const char *path);
gboolean load_prefs_save     (const LoadPrefs *prefs, const char *path, GError **error);

G_END_DECLS
