/* The Resources tab: GNOME System Monitor's four graphs, CPU, Memory and Swap, Network and Disk, each on a card with
 * its legend under it, one card under the other on a phone and two side by side on a wide window. A legend's entry
 * shows its series' value now; a tap on it hides the series in the graph, another shows it again. On a phone with
 * cores of different kinds (big.LITTLE) the CPU's legend has them by cluster: the efficiency cores, the performance
 * cores, the prime cores. */
#pragma once

#include <gtk/gtk.h>

#include "load-sys.h"

G_BEGIN_DECLS

GtkWidget *load_resources_new     (LoadSampler *sampler);
/* the sample just taken, a point on every graph */
void       load_resources_push    (GtkWidget *page, const LoadSample *sample);
/* the seconds the window was hidden, a gap in every graph */
void       load_resources_gap     (GtkWidget *page, int seconds);
/* one column of cards or two (a wide window) */
void       load_resources_set_columns (GtkWidget *page, int columns);

G_END_DECLS
