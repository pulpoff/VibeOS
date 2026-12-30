/* Load's window: the top bar (the tab's name, the search on the Processes tab, ⋮), the three tabs, Resources,
 * Processes and File Systems (on a phone the bottom navigation, on a tablet or in landscape a rail at the side),
 * Settings over them, and the sampling: the graphs a point a second, the process list every few seconds while it
 * shows, the file systems every five seconds while they show, and nothing at all while the window does not show.
 *
 * LOAD_START in the environment opens it somewhere else, for the tests' pictures: "resources", "processes", "fs",
 * "search" (or "search:TEXT", searching for TEXT), "settings", "menu" or "sheet" (Load's own process's details;
 * "sheet:PID" another's). */
#pragma once

#include <gtk/gtk.h>

G_BEGIN_DECLS

GtkWidget *load_window_new (GtkApplication *app);

G_END_DECLS
