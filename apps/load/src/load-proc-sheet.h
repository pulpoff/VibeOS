/* A process's details, in a bottom sheet over the list: what GNOME System Monitor's Properties dialog shows
 * (procproperties.cpp), its values kept up to date, and its actions: End, Force stop, Pause or Resume (GNOME's words
 * for SIGTERM, SIGKILL, SIGSTOP and SIGCONT) and Change priority. End, Force stop and Pause ask first, as GNOME's
 * do; another user's process asks polkit (load-act.h). */
#pragma once

#include <gtk/gtk.h>

#include "load-procs.h"

G_BEGIN_DECLS

typedef struct {
  /* an action was done: the list should read the processes again soon */
  void (*acted)   (gpointer data);
  /* a message for the snackbar */
  void (*message) (const char *text, gpointer data);
  /* the sheet closed (it is going away) */
  void (*closed)  (gpointer data);
  gpointer data;
} LoadProcSheetHost;

/* opens it for `pid` over the window `parent` is in; NULL when the process has gone already */
GtkWidget *load_proc_sheet_open   (GtkWidget *parent, LoadProcs *procs, int pid, const LoadProcSheetHost *host);
/* after load_procs_refresh: the values as they are now, or "This process has ended" */
void       load_proc_sheet_update (GtkWidget *sheet);
int        load_proc_sheet_pid    (GtkWidget *sheet);

G_END_DECLS
