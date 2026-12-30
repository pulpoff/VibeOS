/* load-sys: what the Resources tab shows, read from the kernel's files as GNOME System Monitor reads them through
 * libgtop: the CPU's load in all and by core (/proc/stat), the cores' clusters and clocks (cpufreq), memory, swap and
 * zram (/proc/meminfo, /sys/block/zram*), the network's traffic (/proc/net/dev) and the disks' (/proc/diskstats).
 *
 * Every path is read under a root, "/" on a device and a fixture tree in the tests (load_root_set, or LOAD_ROOT in the
 * app's environment). Nothing here writes, and nothing needs GTK. A value that cannot be read is NAN (a load, a rate)
 * or 0 (a size). */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

/* ---- files under the root ------------------------------------------------------------------------------------- */

/* the root the paths are read under: NULL or "/" for the system's own */
void        load_root_set   (const char *root);
const char *load_root_get   (void);
/* `path` under the root, newly allocated */
char       *load_path       (const char *path);
/* the file's text (at most 4 MiB), or NULL when it cannot be read */
char       *load_read       (const char *path);
char       *load_readf      (const char *format, ...) G_GNUC_PRINTF (1, 2);
/* a whole number at the file's start; FALSE without one */
gboolean    load_read_int   (const char *path, gint64 *value);

/* ---- the cores' clusters -------------------------------------------------------------------------------------- */

/* what a cluster is called on the CPU card: one cluster has no name; two are the efficiency and the performance cores;
 * three or more, the fastest (by its highest clock) are the prime cores */
typedef enum {
  LOAD_CLUSTER_ONLY,
  LOAD_CLUSTER_EFFICIENCY,
  LOAD_CLUSTER_PERFORMANCE,
  LOAD_CLUSTER_PRIME,
} LoadClusterKind;

typedef struct {
  GArray         *cpus;         /* int: its cores' numbers, in order */
  LoadClusterKind kind;
  gint64          max_khz;      /* its highest clock, -1 when not known */
  gint64          cur_khz;      /* its clock now (load_sampler_sample), -1 when not known */
  char           *core_name;    /* "Cortex-A55", "Exynos M4"; NULL when not known */
  char           *policy;       /* the cpufreq policy's directory under the root, NULL without one */
} LoadCluster;

/* a core's name from its MIDR's implementer and part (Arm's /proc/cpuinfo), NULL when it is not one we know */
const char *load_core_name  (guint implementer, guint part);

/* ---- the sampler ---------------------------------------------------------------------------------------------- */

typedef struct {
  /* the CPU: busy percent of all cores together and of each core (n_cpus), NAN before the second sample and for a
   * core that is offline */
  double   cpu_total;
  double  *cpu;
  /* memory, in bytes: used is what is not available (MemTotal - MemAvailable), cache the page cache and buffers */
  guint64  mem_total, mem_used, mem_cache;
  guint64  swap_total, swap_used;
  /* zram, when there is any: what is stored in it, compressed to how much, using how much memory */
  gboolean zram;
  guint64  zram_stored, zram_compressed, zram_memory;
  /* the network, all its interfaces but the loopback and virtual bridges: bytes per second since the last sample
   * (NAN before the second one) and bytes since the system started */
  double   net_rx_rate, net_tx_rate;
  guint64  net_rx_total, net_tx_total;
  /* the disks, whole disks only (no partitions, loops, RAM or zram disks, no device mapper on top of them) */
  double   disk_read_rate, disk_write_rate;
  guint64  disk_read_total, disk_write_total;
} LoadSample;

typedef struct _LoadSampler LoadSampler;

/* reads which cores there are and their clusters */
LoadSampler       *load_sampler_new       (void);
void               load_sampler_free      (LoadSampler *self);
G_DEFINE_AUTOPTR_CLEANUP_FUNC (LoadSampler, load_sampler_free)

int                load_sampler_n_cpus    (LoadSampler *self);
/* the clusters, in the order of their first core; there is always at least one */
const LoadCluster *load_sampler_clusters  (LoadSampler *self, guint *n);
/* the cluster core `cpu` is in */
int                load_sampler_cluster_of (LoadSampler *self, int cpu);

/* One sample, at `now_us` (g_get_monotonic_time): the loads and rates over the time since the one before. `out` is
 * filled in (its cpu array belongs to the sampler, valid until the next sample). */
void               load_sampler_sample    (LoadSampler *self, gint64 now_us, LoadSample *out);
/* forgets the last sample: the next has no loads or rates yet (after a pause, whose average would mean nothing) */
void               load_sampler_reset     (LoadSampler *self);

/* the parts on their own, for the tests: /proc/stat's lines ("cpu" first, then "cpuN") as busy and total jiffies,
 * indexed by core + 1 (0 is all of them); a core with no line has total 0 */
typedef struct {
  guint64 busy, total;
} LoadCpuTimes;

GArray            *load_parse_stat        (const char *text, int n_cpus);
/* /proc/meminfo's KEY in bytes, FALSE when it has none */
gboolean           load_meminfo_get       (const char *text, const char *key, guint64 *bytes);
/* whether the interface is counted in the network's traffic */
gboolean           load_net_counted       (const char *name);
/* /proc/net/dev: received and sent bytes of the counted interfaces */
void               load_parse_net_dev     (const char *text, guint64 *rx, guint64 *tx);
/* whether a device of /proc/diskstats is a whole disk that counts */
gboolean           load_disk_counted      (const char *name);
/* /proc/diskstats: bytes read and written by the counted disks */
void               load_parse_diskstats   (const char *text, guint64 *read, guint64 *written);

G_END_DECLS
