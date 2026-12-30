/* Sensors' numbers without waiting for a sensor.
 *
 * Reading a sensor's file runs its driver, and a driver may sleep for seconds before it answers: the POCO X3's Wi-Fi
 * chip never says its temperature, and its driver waits 5 s for it on every read. A page that reads such a file
 * itself stands still for that long. Here the kernel does the reading (io_uring), and the page takes the answers that
 * are there: a page asks for every file it shows, waits a moment for all of them at once, and then gets each. A sensor
 * that misses the moment is never waited for again: its answer shows at the page's next refresh. One that misses it and
 * then has no answer is not asked again while the app runs, since the driver may hold up more than the reader (the
 * Wi-Fi's holds its lock while it waits).
 *
 * One thread, no locks: a fixed table of sensors, each with one read out at a time into a buffer of its own. Without
 * io_uring (an old kernel, a container that forbids it) the files are read in place, and a slow one only once. */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

/* read the whole number in the file at `path` (under the root, info-sysfs.h), unless its last read is still out */
void     info_live_ask          (const char *path);
/* give the sensors asked a moment to answer: until all of them have, and no longer than the patience */
void     info_live_wait         (void);
/* the number the file last had; FALSE when it has none, or has not said yet */
gboolean info_live_get          (const char *path, gint64 *value);

/* the longest info_live_wait takes, in ms (20): the tests give a loaded machine more */
void     info_live_set_patience (guint ms);

G_END_DECLS
