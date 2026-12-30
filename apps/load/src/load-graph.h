/* LoadGraph: one of the Resources tab's graphs, GNOME System Monitor's load graph drawn in VibeOS's colours: the last
 * minute of a few series, a point a second, scrolling from the right, over a grid of 10-second columns.
 *
 * A percentage graph runs from 0 to 100 %; a rate graph (bytes per second) to a round number over the highest value
 * shown, as GNOME's network and disk graphs do. A series can be hidden (its legend tapped) and comes back as it
 * was. A point that is NAN is a gap (no sample: the window was hidden).
 *
 * It redraws only while it is on the screen: a new point while it is scrolled out of sight (or on a tab that does not
 * show) only marks it, and it draws once it comes into view (load_graph_check_view, which the page calls as it
 * scrolls). */
#pragma once

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* points per series: a minute of seconds, both ends included */
#define LOAD_HISTORY 61

typedef enum {
  LOAD_GRAPH_PERCENT,
  LOAD_GRAPH_RATE,
} LoadGraphScale;

#define LOAD_TYPE_GRAPH (load_graph_get_type ())
G_DECLARE_FINAL_TYPE (LoadGraph, load_graph, LOAD, GRAPH, GtkWidget)

GtkWidget *load_graph_new          (LoadGraphScale scale);
/* a series drawn `width` dp wide; returns its index */
int        load_graph_add_series   (LoadGraph *self, double width);
/* its colour (the page works the colours out from the theme, and sets them again when it changes) */
void       load_graph_set_color    (LoadGraph *self, int series, const GdkRGBA *color);
void       load_graph_set_visible  (LoadGraph *self, int series, gboolean visible);
gboolean   load_graph_get_visible  (LoadGraph *self, int series);
/* a light fill under each line (the graphs with one or two series) */
void       load_graph_set_fill     (LoadGraph *self, gboolean fill);
/* the newest point of every series, in their order (NAN: none) */
void       load_graph_push         (LoadGraph *self, const double *values);
/* `seconds` points of no value: the time the window was hidden */
void       load_graph_gap          (LoadGraph *self, int seconds);
/* the scale's top now: 100 for a percentage graph, the round rate over the highest point shown for a rate graph */
double     load_graph_get_top      (LoadGraph *self);
/* draws now if it was marked and is on the screen now */
void       load_graph_check_view   (LoadGraph *self);

/* the rate graphs' top for a highest value: 1, 2 or 5 times a power of ten, over it; at least 1 kB/s */
double     load_graph_round_top    (double highest);

G_END_DECLS
