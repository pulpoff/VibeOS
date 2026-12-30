/* The Processes tab: GNOME System Monitor's process list (proctable.cpp) for a phone. A search field (opened from the
 * top bar), two chips for whose processes show (the user's own, GNOME's default, or all), then the list: each
 * process's icon and name, CPU %, memory and PID, sorted by a tap on a column's heading (another tap turns the order
 * round). The other columns (user, status, CPU time, priority) are options: on a phone they are a second line under
 * the name; on a wide window, columns of their own. A tap on a process opens its details (load-proc-sheet.h). */
#pragma once

#include <gtk/gtk.h>

#include "load-prefs.h"
#include "load-procs.h"

G_BEGIN_DECLS

typedef struct {
  /* a process tapped: `row` is the widget it was tapped on */
  void (*open)    (int pid, GtkWidget *row, gpointer data);
  /* whose, the sort or its order changed (the prefs are new already): to save them */
  void (*changed) (gpointer data);
  gpointer data;
} LoadProcPageHost;

GtkWidget *load_proc_page_new         (LoadProcs *procs, LoadPrefs *prefs, const LoadProcPageHost *host);
/* after load_procs_refresh: the list as it is now */
void       load_proc_page_update      (GtkWidget *page);
/* the search field: open (and focused) or closed (and the search with it) */
void       load_proc_page_set_search  (GtkWidget *page, gboolean open);
gboolean   load_proc_page_get_search  (GtkWidget *page);
/* the search's text (the field opened with it) */
void       load_proc_page_set_query   (GtkWidget *page, const char *query);
/* the extra columns as columns (a wide window) or as the second line */
void       load_proc_page_set_wide    (GtkWidget *page, gboolean wide);
/* the prefs' columns or whose changed (Settings) */
void       load_proc_page_prefs_changed (GtkWidget *page);
/* the number of processes the list shows (the tests') */
guint      load_proc_page_count       (GtkWidget *page);

G_END_DECLS
