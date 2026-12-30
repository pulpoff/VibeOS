/* load-format: Load's numbers and names in words, as GNOME System Monitor writes them (util.cpp): sizes in the SI
 * units GLib writes ("2.1 GB"), rates per second, percentages with one decimal, CPU time as minutes, seconds and
 * hundredths, a process's status and its priority in words. No GTK here. */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

/* "2.1 GB" */
char       *load_format_size      (guint64 bytes);
/* "12.3 kB/s"; NAN gives "" */
char       *load_format_rate      (double bytes_per_second);
/* "12.3%" (GNOME's "%.1f%%"); NAN gives "–" */
char       *load_format_percent   (double percent);
/* the CPU column: "12.3" (NAN: "–") */
char       *load_format_cpu       (double percent);
/* CPU time from clock ticks: "1:02.35" (minutes, seconds, hundredths), "1:02:35", "2d03h", "1w2d" */
char       *load_format_duration  (guint64 ticks, long ticks_per_second);
/* a clock in kHz: "1.95 GHz", "576 MHz" */
char       *load_format_clock     (gint64 khz);
/* the status of /proc's state letter: Running, Sleeping, Uninterruptible, Stopped, Zombie */
const char *load_status_name      (char state);
/* GNOME's five priorities by the nice value: Very high, High, Normal, Low, Very low */
const char *load_priority_name    (int nice);
/* the nice value each of GNOME's five priorities sets: -20, -5, 0, 5, 19 */
#define LOAD_N_PRIORITIES 5
int         load_priority_nice    (int index);

/* the names of the priorities, for the picker, in that order */
const char *load_priority_label   (int index);

G_END_DECLS
