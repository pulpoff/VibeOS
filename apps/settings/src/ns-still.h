/* A drawing that stays as it is while the page scrolls (ns-still.c): a chart, a bar. */
#pragma once

#include <gtk/gtk.h>

/* a GtkDrawingArea whose @draw runs when the area changes (its size, its colours, gtk_widget_queue_draw), not in every
 * frame; do not set a draw function on it with GTK's own call */
GtkWidget *ns_still_new (GtkDrawingAreaDrawFunc draw, gpointer data);
