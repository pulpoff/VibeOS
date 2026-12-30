/* The File Systems tab: GNOME System Monitor's (disks.cpp) as cards: each mounted file system's directory, its device
 * and type, a bar of its use, and its used, free, available and total space. A tap on one opens its directory in
 * Files. */
#pragma once

#include <gtk/gtk.h>

G_BEGIN_DECLS

typedef struct {
  void (*message) (const char *text, gpointer data);
  gpointer data;
} LoadFsPageHost;

GtkWidget *load_fs_page_new       (const LoadFsPageHost *host);
/* reads the file systems again (`show_all`: the kernel's own too, and those with no size) */
void       load_fs_page_update    (GtkWidget *page, gboolean show_all);
void       load_fs_page_set_columns (GtkWidget *page, int columns);

G_END_DECLS
