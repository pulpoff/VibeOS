/* Load's numbers in words (load-format.h). The formats and their translators' comments are GNOME System Monitor's
 * (util.cpp, load-graph.cpp), so its translations of them are Load's too.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-format.h"

#include <glib/gi18n.h>
#include <math.h>

char *
load_format_size (guint64 bytes)
{
  return g_format_size_full (bytes, G_FORMAT_SIZE_DEFAULT);
}

char *
load_format_rate (double bytes_per_second)
{
  g_autofree char *size = NULL;

  if (isnan (bytes_per_second))
    return g_strdup ("");
  size = g_format_size_full ((guint64) MAX (bytes_per_second, 0), G_FORMAT_SIZE_DEFAULT);
  /* TRANSLATORS: a rate: %s is a size ("12.3 kB"), per second */
  return g_strdup_printf (_("%s/s"), size);
}

char *
load_format_percent (double percent)
{
  if (isnan (percent))
    return g_strdup ("–");
  /* TRANSLATORS: a percentage, as the graphs' legends show it ("12.3%") */
  return g_strdup_printf (_("%.1f%%"), percent);
}

char *
load_format_cpu (double percent)
{
  if (isnan (percent))
    return g_strdup ("–");
  return g_strdup_printf ("%.1f", percent);
}

/* GNOME's divide: the quotient into *q, the rest left in *r */
static gboolean
divide (unsigned *q, unsigned *r, unsigned d)
{
  *q = *r / d;
  *r = *r % d;
  return *q != 0;
}

char *
load_format_duration (guint64 ticks, long ticks_per_second)
{
  unsigned centiseconds = (unsigned) MIN (ticks * 100 / (guint64) MAX (ticks_per_second, 1), G_MAXUINT);
  unsigned weeks = 0, days = 0, hours = 0, minutes = 0, seconds = 0;

  (void) (divide (&seconds, &centiseconds, 100) && divide (&minutes, &seconds, 60) && divide (&hours, &minutes, 60)
          && divide (&days, &hours, 24) && divide (&weeks, &days, 7));
  if (weeks)
    /* xgettext: weeks, days */
    return g_strdup_printf (_("%uw%ud"), weeks, days);
  if (days)
    /* xgettext: days, hours (0 -> 23) */
    return g_strdup_printf (_("%ud%02uh"), days, hours);
  if (hours)
    /* xgettext: hours (0 -> 23), minutes, seconds */
    return g_strdup_printf (_("%u:%02u:%02u"), hours, minutes, seconds);
  /* xgettext: minutes, seconds, centiseconds */
  return g_strdup_printf (_("%u:%02u.%02u"), minutes, seconds, centiseconds);
}

char *
load_format_clock (gint64 khz)
{
  if (khz < 0)
    return g_strdup ("");
  if (khz >= 1000000)
    /* TRANSLATORS: a core's clock in gigahertz */
    return g_strdup_printf (_("%.2f GHz"), khz / 1000000.0);
  /* TRANSLATORS: a core's clock in megahertz */
  return g_strdup_printf (_("%.0f MHz"), khz / 1000.0);
}

const char *
load_status_name (char state)
{
  switch (state)
    {
    case 'R':
      return _("Running");
    case 'T':
    case 't':
      return _("Stopped");
    case 'Z':
    case 'X':
      return _("Zombie");
    case 'D':
      return _("Uninterruptible");
    default:
      return _("Sleeping");
    }
}

const char *
load_priority_name (int nice)
{
  /* GNOME's bands (procman::get_nice_level) */
  if (nice < -7)
    return load_priority_label (0);
  if (nice < -2)
    return load_priority_label (1);
  if (nice < 3)
    return load_priority_label (2);
  if (nice < 7)
    return load_priority_label (3);
  return load_priority_label (4);
}

int
load_priority_nice (int index)
{
  static const int nice[LOAD_N_PRIORITIES] = { -20, -5, 0, 5, 19 };

  return nice[CLAMP (index, 0, LOAD_N_PRIORITIES - 1)];
}

const char *
load_priority_label (int index)
{
  switch (index)
    {
    case 0:
      return _("Very high");
    case 1:
      return _("High");
    case 2:
      return _("Normal");
    case 3:
      return _("Low");
    default:
      return _("Very low");
    }
}
