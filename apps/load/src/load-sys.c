/* Load's readers of the kernel's files (load-sys.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-sys.h"

#include <math.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---- files under the root ------------------------------------------------------------------------------------- */

static char *root;

void
load_root_set (const char *path)
{
  g_free (root);
  root = path && *path && strcmp (path, "/") ? g_strdup (path) : NULL;
}

const char *
load_root_get (void)
{
  return root ? root : "/";
}

char *
load_path (const char *path)
{
  return root ? g_build_filename (root, path, NULL) : g_strdup (path);
}

char *
load_read (const char *path)
{
  g_autofree char *full = load_path (path);
  g_autoptr(GError) error = NULL;
  char *text = NULL;
  gsize length = 0;

  /* (proc's files have no size: g_file_get_contents reads them to their end) */
  if (!g_file_get_contents (full, &text, &length, &error))
    return NULL;
  if (length > 4 * 1024 * 1024)
    {
      g_free (text);
      return NULL;
    }
  return text;
}

char *
load_readf (const char *format, ...)
{
  g_autofree char *path = NULL;
  va_list args;

  va_start (args, format);
  path = g_strdup_vprintf (format, args);
  va_end (args);
  return load_read (path);
}

gboolean
load_read_int (const char *path, gint64 *value)
{
  g_autofree char *text = load_read (path);
  char *end;
  gint64 v;

  if (!text)
    return FALSE;
  v = g_ascii_strtoll (g_strchug (text), &end, 0);
  if (end == text)
    return FALSE;
  *value = v;
  return TRUE;
}

/* ---- the cores' names ----------------------------------------------------------------------------------------- */

typedef struct {
  guint       implementer, part;
  const char *name;
} CoreName;

/* the cores of the SoCs VibeOS runs on and their neighbours: Arm's own (implementer 0x41), Samsung's (0x53),
 * Qualcomm's Kryo (0x51) as their MIDR names them */
static const CoreName core_names[] = {
  { 0x41, 0xd03, "Cortex-A53" }, { 0x41, 0xd04, "Cortex-A35" }, { 0x41, 0xd05, "Cortex-A55" },
  { 0x41, 0xd07, "Cortex-A57" }, { 0x41, 0xd08, "Cortex-A72" }, { 0x41, 0xd09, "Cortex-A73" },
  { 0x41, 0xd0a, "Cortex-A75" }, { 0x41, 0xd0b, "Cortex-A76" }, { 0x41, 0xd0d, "Cortex-A77" },
  { 0x41, 0xd41, "Cortex-A78" }, { 0x41, 0xd44, "Cortex-X1" }, { 0x41, 0xd46, "Cortex-A510" },
  { 0x41, 0xd47, "Cortex-A710" }, { 0x41, 0xd48, "Cortex-X2" }, { 0x41, 0xd4d, "Cortex-A715" },
  { 0x41, 0xd4e, "Cortex-X3" }, { 0x41, 0xd80, "Cortex-A520" }, { 0x41, 0xd81, "Cortex-A720" },
  { 0x41, 0xd82, "Cortex-X4" },
  { 0x51, 0x800, "Kryo 2xx Gold" }, { 0x51, 0x801, "Kryo 2xx Silver" }, { 0x51, 0x802, "Kryo 3xx Gold" },
  { 0x51, 0x803, "Kryo 3xx Silver" }, { 0x51, 0x804, "Kryo 4xx Gold" }, { 0x51, 0x805, "Kryo 4xx Silver" },
  { 0x53, 0x001, "Exynos M1" }, { 0x53, 0x002, "Exynos M3" }, { 0x53, 0x003, "Exynos M4" },
  { 0x53, 0x004, "Exynos M5" },
};

const char *
load_core_name (guint implementer, guint part)
{
  for (gsize i = 0; i < G_N_ELEMENTS (core_names); i++)
    if (core_names[i].implementer == implementer && core_names[i].part == part)
      return core_names[i].name;
  return NULL;
}

/* ---- the parsers ---------------------------------------------------------------------------------------------- */

GArray *
load_parse_stat (const char *text, int n_cpus)
{
  GArray *times = g_array_new (FALSE, TRUE, sizeof (LoadCpuTimes));
  g_auto(GStrv) lines = g_strsplit (text ? text : "", "\n", -1);

  g_array_set_size (times, n_cpus + 1);
  for (char **line = lines; *line; line++)
    {
      char *p = *line, *end;
      guint64 field[10] = { 0 }, total = 0;
      int index, n = 0;

      if (strncmp (p, "cpu", 3))
        continue;
      p += 3;
      if (*p == ' ')
        index = 0;
      else
        {
          index = (int) strtol (p, &end, 10) + 1;
          if (end == p || index < 1 || index > n_cpus)
            continue;
          p = end;
        }
      /* user nice system idle iowait irq softirq steal guest guest_nice: guest time is already in user's */
      while (n < 10)
        {
          guint64 v = g_ascii_strtoull (p, &end, 10);

          if (end == p)
            break;
          field[n++] = v;
          p = end;
        }
      if (n < 4)
        continue;
      for (int i = 0; i < MIN (n, 8); i++)
        total += field[i];
      g_array_index (times, LoadCpuTimes, index).total = total;
      g_array_index (times, LoadCpuTimes, index).busy = total - field[3] - (n > 4 ? field[4] : 0);
    }
  return times;
}

gboolean
load_meminfo_get (const char *text, const char *key, guint64 *bytes)
{
  gsize len = strlen (key);

  for (const char *p = text; p && *p; )
    {
      if (!strncmp (p, key, len) && p[len] == ':')
        {
          char *end;
          guint64 v = g_ascii_strtoull (p + len + 1, &end, 10);

          if (end == p + len + 1)
            return FALSE;
          while (*end == ' ')
            end++;
          *bytes = !strncmp (end, "kB", 2) ? v * 1024 : v;
          return TRUE;
        }
      p = strchr (p, '\n');
      if (p)
        p++;
    }
  return FALSE;
}

gboolean
load_net_counted (const char *name)
{
  /* the loopback, and the bridges and their ends that containers and virtual machines add: their traffic is the real
   * interfaces' counted again; so is a Qualcomm modem's rmnet_ipa0 the rmnet_data interfaces' over it (it has no
   * address, which is how GNOME's leaves it out) */
  static const char *const skip[] = { "veth", "docker", "br-", "virbr", "vnet", "lxcbr", "lxdbr", "podman", "cni",
                                      "flannel", "dummy", "ifb", "rmnet_ipa", NULL };

  if (!strcmp (name, "lo"))
    return FALSE;
  for (int i = 0; skip[i]; i++)
    if (g_str_has_prefix (name, skip[i]))
      return FALSE;
  return TRUE;
}

void
load_parse_net_dev (const char *text, guint64 *rx, guint64 *tx)
{
  g_auto(GStrv) lines = g_strsplit (text ? text : "", "\n", -1);

  *rx = *tx = 0;
  for (char **line = lines; *line; line++)
    {
      char *colon = strchr (*line, ':'), *p, *end;
      guint64 field[9];
      g_autofree char *name = NULL;

      if (!colon)
        continue;
      name = g_strstrip (g_strndup (*line, colon - *line));
      if (!*name || !load_net_counted (name))
        continue;
      p = colon + 1;
      /* receive: bytes packets errs drop fifo frame compressed multicast; then transmit: bytes ... */
      for (int i = 0; i < 9; i++, p = end)
        {
          field[i] = g_ascii_strtoull (p, &end, 10);
          if (end == p)
            goto next;
        }
      *rx += field[0];
      *tx += field[8];
    next:
      ;
    }
}

gboolean
load_disk_counted (const char *name)
{
  static const char *const skip[] = { "loop", "ram", "zram", "dm-", "md", "sr", "fd", "nbd", NULL };
  g_autofree char *dir = NULL, *path = NULL;

  for (int i = 0; skip[i]; i++)
    if (g_str_has_prefix (name, skip[i]))
      return FALSE;
  /* an eMMC's boot and replay-protected areas are block devices of their own, not disks with data */
  if (strstr (name, "boot") || g_str_has_suffix (name, "rpmb"))
    return FALSE;
  /* a whole disk is in /sys/block; a partition only inside its disk's directory */
  dir = g_build_filename ("/sys/block", name, NULL);
  path = load_path (dir);
  return g_file_test (path, G_FILE_TEST_EXISTS);
}

void
load_parse_diskstats (const char *text, guint64 *read, guint64 *written)
{
  g_auto(GStrv) lines = g_strsplit (text ? text : "", "\n", -1);

  *read = *written = 0;
  for (char **line = lines; *line; line++)
    {
      unsigned major, minor;
      char name[64];
      unsigned long long reads, rmerged, rsectors, rticks, writes, wmerged, wsectors;

      /* major minor name reads merged sectors ticks writes merged sectors ...: a sector here is always 512 bytes */
      if (sscanf (*line, " %u %u %63s %llu %llu %llu %llu %llu %llu %llu", &major, &minor, name, &reads, &rmerged,
                  &rsectors, &rticks, &writes, &wmerged, &wsectors) != 10)
        continue;
      if (!load_disk_counted (name))
        continue;
      *read += (guint64) rsectors * 512;
      *written += (guint64) wsectors * 512;
    }
}

/* ---- the clusters --------------------------------------------------------------------------------------------- */

struct _LoadSampler {
  int          n_cpus;
  GArray      *clusters;        /* LoadCluster */
  int         *cluster_of;      /* by core */
  double      *cpu;             /* the last sample's loads, by core */
  GArray      *prev_cpu;        /* LoadCpuTimes, NULL before the first sample */
  gboolean     have_prev;
  gint64       prev_us;
  guint64      prev_rx, prev_tx, prev_read, prev_written;
};

static int
count_cpus (void)
{
  g_autofree char *present = load_read ("/sys/devices/system/cpu/present");
  g_autofree char *stat = NULL;
  int n = 0;

  /* "0-7", "0": the highest number + 1 */
  if (present)
    {
      g_auto(GStrv) parts = g_strsplit_set (g_strstrip (present), ",-", -1);

      for (char **p = parts; *p; p++)
        n = MAX (n, atoi (*p) + 1);
      if (n > 0)
        return n;
    }
  /* else the lines of /proc/stat */
  stat = load_read ("/proc/stat");
  for (char *p = stat; p && (p = strstr (p, "\ncpu")); p++)
    if (g_ascii_isdigit (p[4]))
      n = MAX (n, atoi (p + 4) + 1);
  return MAX (n, 1);
}

/* "0 1 2 3" or "0-3,5" */
static void
parse_list (const char *text, GArray *out)
{
  g_auto(GStrv) parts = g_strsplit_set (text ? text : "", ", \n", -1);

  for (char **p = parts; *p; p++)
    {
      char *dash = strchr (*p, '-');
      int lo, hi;

      if (!**p)
        continue;
      lo = atoi (*p);
      hi = dash ? atoi (dash + 1) : lo;
      for (int i = lo; i <= hi && i - lo < 4096; i++)
        g_array_append_val (out, i);
    }
}

/* each processor's MIDR implementer and part, from /proc/cpuinfo (Arm's); x86 has none */
static void
read_midr (int n_cpus, guint *implementer, guint *part)
{
  g_autofree char *text = load_read ("/proc/cpuinfo");
  g_auto(GStrv) lines = g_strsplit (text ? text : "", "\n", -1);
  int cpu = -1;

  for (char **line = lines; *line; line++)
    {
      char *colon = strchr (*line, ':');
      g_autofree char *key = NULL;

      if (!colon)
        continue;
      key = g_strstrip (g_strndup (*line, colon - *line));
      if (!strcmp (key, "processor"))
        cpu = atoi (colon + 1);
      else if (cpu >= 0 && cpu < n_cpus && !strcmp (key, "CPU implementer"))
        implementer[cpu] = (guint) g_ascii_strtoull (colon + 1, NULL, 0);
      else if (cpu >= 0 && cpu < n_cpus && !strcmp (key, "CPU part"))
        part[cpu] = (guint) g_ascii_strtoull (colon + 1, NULL, 0);
    }
}

static void
cluster_clear (gpointer data)
{
  LoadCluster *cluster = data;

  g_array_unref (cluster->cpus);
  g_free (cluster->core_name);
  g_free (cluster->policy);
}

static int
compare_first (gconstpointer a, gconstpointer b)
{
  const LoadCluster *x = a, *y = b;

  return g_array_index (x->cpus, int, 0) - g_array_index (y->cpus, int, 0);
}

/* the cpufreq policies are the clusters (the cores that share a clock); policies alike (the same highest clock and
 * the same core: a computer's one policy per core) are one cluster */
static void
read_clusters (LoadSampler *self)
{
  g_autofree char *dir = load_path ("/sys/devices/system/cpu/cpufreq");
  g_autoptr(GDir) d = g_dir_open (dir, 0, NULL);
  g_autofree guint *implementer = g_new0 (guint, self->n_cpus), *part = g_new0 (guint, self->n_cpus);
  g_autofree gboolean *taken = g_new0 (gboolean, self->n_cpus);
  GArray *clusters = self->clusters;
  const char *name;
  GArray *sorted;

  read_midr (self->n_cpus, implementer, part);
  while (d && (name = g_dir_read_name (d)))
    {
      g_autofree char *policy = NULL, *cpus = NULL, *path = NULL;
      LoadCluster cluster = { 0 };
      gint64 khz;

      if (!g_str_has_prefix (name, "policy"))
        continue;
      policy = g_build_filename ("/sys/devices/system/cpu/cpufreq", name, NULL);
      cpus = load_readf ("%s/related_cpus", policy);
      if (!cpus)
        cpus = load_readf ("%s/affected_cpus", policy);
      cluster.cpus = g_array_new (FALSE, FALSE, sizeof (int));
      parse_list (cpus, cluster.cpus);
      for (guint i = 0; i < cluster.cpus->len; i++)
        if (g_array_index (cluster.cpus, int, i) >= self->n_cpus || taken[g_array_index (cluster.cpus, int, i)])
          g_array_remove_index (cluster.cpus, i--);
      if (cluster.cpus->len == 0)
        {
          g_array_unref (cluster.cpus);
          continue;
        }
      for (guint i = 0; i < cluster.cpus->len; i++)
        taken[g_array_index (cluster.cpus, int, i)] = TRUE;
      path = g_build_filename (policy, "cpuinfo_max_freq", NULL);
      cluster.max_khz = load_read_int (path, &khz) ? khz : -1;
      cluster.cur_khz = -1;
      cluster.policy = g_steal_pointer (&policy);
      g_array_append_val (clusters, cluster);
    }
  /* the cores no policy has (no cpufreq): one cluster of their own */
  {
    LoadCluster rest = { .cpus = g_array_new (FALSE, FALSE, sizeof (int)), .max_khz = -1, .cur_khz = -1 };

    for (int i = 0; i < self->n_cpus; i++)
      if (!taken[i])
        g_array_append_val (rest.cpus, i);
    if (rest.cpus->len)
      g_array_append_val (clusters, rest);
    else
      g_array_unref (rest.cpus);
  }
  g_array_sort (clusters, compare_first);

  /* alike policies merged */
  for (guint i = 0; i < clusters->len; i++)
    for (guint j = i + 1; j < clusters->len; j++)
      {
        LoadCluster *a = &g_array_index (clusters, LoadCluster, i), *b = &g_array_index (clusters, LoadCluster, j);
        int ca = g_array_index (a->cpus, int, 0), cb = g_array_index (b->cpus, int, 0);

        if (a->max_khz != b->max_khz || implementer[ca] != implementer[cb] || part[ca] != part[cb])
          continue;
        g_array_append_vals (a->cpus, b->cpus->data, b->cpus->len);
        /* (the array's clear function frees b's parts) */
        g_array_remove_index (clusters, j--);
      }

  for (guint i = 0; i < clusters->len; i++)
    {
      LoadCluster *c = &g_array_index (clusters, LoadCluster, i);
      int first = g_array_index (c->cpus, int, 0);
      const char *core = load_core_name (implementer[first], part[first]);

      c->core_name = g_strdup (core);
      for (guint k = 0; k < c->cpus->len; k++)
        self->cluster_of[g_array_index (c->cpus, int, k)] = (int) i;
    }

  /* their names, by their highest clocks: the slowest are the efficiency cores, the fastest the performance cores,
   * or with three or more clusters the prime cores (and the ones between them the performance cores) */
  if (clusters->len == 1)
    {
      g_array_index (clusters, LoadCluster, 0).kind = LOAD_CLUSTER_ONLY;
      return;
    }
  sorted = g_array_sized_new (FALSE, FALSE, sizeof (gint64), clusters->len);
  for (guint i = 0; i < clusters->len; i++)
    g_array_append_val (sorted, g_array_index (clusters, LoadCluster, i).max_khz);
  for (guint i = 0; i < clusters->len; i++)
    {
      LoadCluster *c = &g_array_index (clusters, LoadCluster, i);
      guint lower = 0, higher = 0;

      for (guint k = 0; k < sorted->len; k++)
        {
          gint64 other = g_array_index (sorted, gint64, k);

          lower += other < c->max_khz;
          higher += other > c->max_khz;
        }
      if (lower == 0)
        c->kind = LOAD_CLUSTER_EFFICIENCY;
      else if (higher == 0 && clusters->len >= 3)
        c->kind = LOAD_CLUSTER_PRIME;
      else
        c->kind = LOAD_CLUSTER_PERFORMANCE;
    }
  g_array_unref (sorted);
}

/* ---- the sampler ---------------------------------------------------------------------------------------------- */

LoadSampler *
load_sampler_new (void)
{
  LoadSampler *self = g_new0 (LoadSampler, 1);

  self->n_cpus = count_cpus ();
  self->cluster_of = g_new0 (int, self->n_cpus);
  self->cpu = g_new (double, self->n_cpus);
  for (int i = 0; i < self->n_cpus; i++)
    self->cpu[i] = NAN;
  self->clusters = g_array_new (FALSE, TRUE, sizeof (LoadCluster));
  g_array_set_clear_func (self->clusters, cluster_clear);
  read_clusters (self);
  return self;
}

void
load_sampler_free (LoadSampler *self)
{
  if (!self)
    return;
  g_array_unref (self->clusters);
  g_clear_pointer (&self->prev_cpu, g_array_unref);
  g_free (self->cluster_of);
  g_free (self->cpu);
  g_free (self);
}

int
load_sampler_n_cpus (LoadSampler *self)
{
  return self->n_cpus;
}

const LoadCluster *
load_sampler_clusters (LoadSampler *self, guint *n)
{
  *n = self->clusters->len;
  return (const LoadCluster *) self->clusters->data;
}

int
load_sampler_cluster_of (LoadSampler *self, int cpu)
{
  return cpu >= 0 && cpu < self->n_cpus ? self->cluster_of[cpu] : 0;
}

void
load_sampler_reset (LoadSampler *self)
{
  self->have_prev = FALSE;
}

static double
busy_percent (const LoadCpuTimes *now, const LoadCpuTimes *was)
{
  if (!now->total || !was->total || now->total <= was->total || now->busy < was->busy)
    return NAN;
  return CLAMP (100.0 * (double) (now->busy - was->busy) / (double) (now->total - was->total), 0.0, 100.0);
}

static void
read_memory (LoadSample *out)
{
  g_autofree char *text = load_read ("/proc/meminfo");
  guint64 total = 0, available = 0, free_ = 0, buffers = 0, cached = 0, swap_total = 0, swap_free = 0;

  load_meminfo_get (text, "MemTotal", &total);
  if (!load_meminfo_get (text, "MemAvailable", &available))
    {
      /* (kernels before 3.14) */
      load_meminfo_get (text, "MemFree", &free_);
      load_meminfo_get (text, "Buffers", &buffers);
      load_meminfo_get (text, "Cached", &cached);
      available = free_ + buffers + cached;
    }
  load_meminfo_get (text, "Buffers", &buffers);
  load_meminfo_get (text, "Cached", &cached);
  load_meminfo_get (text, "SwapTotal", &swap_total);
  load_meminfo_get (text, "SwapFree", &swap_free);
  out->mem_total = total;
  out->mem_used = total > available ? total - available : 0;
  out->mem_cache = buffers + cached;
  out->swap_total = swap_total;
  out->swap_used = swap_total > swap_free ? swap_total - swap_free : 0;
}

static void
read_zram (LoadSample *out)
{
  g_autofree char *dir = load_path ("/sys/block");
  g_autoptr(GDir) d = g_dir_open (dir, 0, NULL);
  const char *name;

  out->zram = FALSE;
  out->zram_stored = out->zram_compressed = out->zram_memory = 0;
  while (d && (name = g_dir_read_name (d)))
    {
      g_autofree char *mm = NULL;
      unsigned long long orig = 0, compr = 0, used = 0;

      if (!g_str_has_prefix (name, "zram"))
        continue;
      /* mm_stat: orig_data_size compr_data_size mem_used_total ... (bytes) */
      mm = load_readf ("/sys/block/%s/mm_stat", name);
      if (!mm || sscanf (mm, "%llu %llu %llu", &orig, &compr, &used) != 3)
        continue;
      out->zram = TRUE;
      out->zram_stored += orig;
      out->zram_compressed += compr;
      out->zram_memory += used;
    }
}

static double
rate (guint64 now, guint64 was, double seconds)
{
  if (seconds <= 0 || now < was)
    return NAN;
  return (double) (now - was) / seconds;
}

void
load_sampler_sample (LoadSampler *self, gint64 now_us, LoadSample *out)
{
  g_autofree char *stat = load_read ("/proc/stat");
  g_autofree char *net = load_read ("/proc/net/dev");
  g_autofree char *disks = load_read ("/proc/diskstats");
  GArray *times = load_parse_stat (stat, self->n_cpus);
  double seconds = self->have_prev ? (double) (now_us - self->prev_us) / G_USEC_PER_SEC : 0;
  guint64 rx, tx, read, written;

  memset (out, 0, sizeof *out);
  out->cpu = self->cpu;
  out->cpu_total = self->have_prev && self->prev_cpu
                   ? busy_percent (&g_array_index (times, LoadCpuTimes, 0),
                                   &g_array_index (self->prev_cpu, LoadCpuTimes, 0))
                   : NAN;
  for (int i = 0; i < self->n_cpus; i++)
    self->cpu[i] = self->have_prev && self->prev_cpu
                   ? busy_percent (&g_array_index (times, LoadCpuTimes, i + 1),
                                   &g_array_index (self->prev_cpu, LoadCpuTimes, i + 1))
                   : NAN;
  g_clear_pointer (&self->prev_cpu, g_array_unref);
  self->prev_cpu = times;

  read_memory (out);
  read_zram (out);

  load_parse_net_dev (net, &rx, &tx);
  load_parse_diskstats (disks, &read, &written);
  out->net_rx_total = rx;
  out->net_tx_total = tx;
  out->disk_read_total = read;
  out->disk_write_total = written;
  out->net_rx_rate = self->have_prev ? rate (rx, self->prev_rx, seconds) : NAN;
  out->net_tx_rate = self->have_prev ? rate (tx, self->prev_tx, seconds) : NAN;
  out->disk_read_rate = self->have_prev ? rate (read, self->prev_read, seconds) : NAN;
  out->disk_write_rate = self->have_prev ? rate (written, self->prev_written, seconds) : NAN;
  self->prev_rx = rx;
  self->prev_tx = tx;
  self->prev_read = read;
  self->prev_written = written;

  /* the clusters' clocks now */
  for (guint i = 0; i < self->clusters->len; i++)
    {
      LoadCluster *c = &g_array_index (self->clusters, LoadCluster, i);
      g_autofree char *path = c->policy ? g_build_filename (c->policy, "scaling_cur_freq", NULL) : NULL;
      gint64 khz;

      c->cur_khz = path && load_read_int (path, &khz) ? khz : -1;
    }

  self->prev_us = now_us;
  self->have_prev = TRUE;
}
