/* The Resources tab's readers (load-sys.h), on the fixture tree of a phone (an Exynos 9820's three clusters) */
#include "load-sys.h"

#include <glib/gstdio.h>
#include <math.h>
#include <stdlib.h>

static char *
fixture (void)
{
  return g_build_filename (g_getenv ("LOAD_FIXTURES"), "phone", NULL);
}

static void
use_fixture (void)
{
  g_autofree char *root = fixture ();

  load_root_set (root);
}

/* a copy of the fixture tree, to change between two samples */
static char *
copy_fixture (void)
{
  g_autofree char *root = fixture ();
  char *tmp = g_dir_make_tmp ("load-sys-XXXXXX", NULL);
  g_autofree char *command = g_strdup_printf ("cp -a '%s'/. '%s'", root, tmp);

  g_assert_nonnull (tmp);
  g_assert_cmpint (system (command), ==, 0);
  load_root_set (tmp);
  return tmp;
}

static void
remove_tree (const char *dir)
{
  g_autofree char *command = g_strdup_printf ("rm -r '%s'", dir);

  g_assert_true (g_str_has_prefix (dir, g_get_tmp_dir ()));
  g_assert_cmpint (system (command), ==, 0);
}

static void
put (const char *root, const char *path, const char *text)
{
  g_autofree char *full = g_build_filename (root, path, NULL);

  g_assert_true (g_file_set_contents (full, text, -1, NULL));
}

static void
test_root (void)
{
  g_autofree char *text = NULL, *missing = NULL;
  gint64 v = 0;

  load_root_set (NULL);
  g_assert_cmpstr (load_root_get (), ==, "/");
  load_root_set ("/");
  g_assert_cmpstr (load_root_get (), ==, "/");
  use_fixture ();
  g_assert_cmpstr (load_root_get (), !=, "/");
  text = load_read ("/sys/devices/system/cpu/present");
  g_assert_cmpstr (text, ==, "0-7\n");
  g_assert_true (load_read_int ("/sys/devices/system/cpu/cpufreq/policy6/cpuinfo_max_freq", &v));
  g_assert_cmpint (v, ==, 2730000);
  missing = load_read ("/proc/nothing");
  g_assert_null (missing);
  g_assert_false (load_read_int ("/proc/nothing", &v));
}

static void
test_parse_stat (void)
{
  const char *text = "cpu  100 0 50 800 50 0 0 0 0 0\ncpu0 60 0 30 400 10 0 0 0 0 0\n"
                     "cpu2 40 0 20 400 40 0 0 0 0 0\nintr 5\n";
  g_autoptr(GArray) times = load_parse_stat (text, 3);
  LoadCpuTimes *t = (LoadCpuTimes *) times->data;

  g_assert_cmpuint (times->len, ==, 4);
  /* busy: all but idle and iowait */
  g_assert_cmpuint (t[0].total, ==, 1000);
  g_assert_cmpuint (t[0].busy, ==, 150);
  g_assert_cmpuint (t[1].total, ==, 500);
  g_assert_cmpuint (t[1].busy, ==, 90);
  /* cpu1 is offline: no line */
  g_assert_cmpuint (t[2].total, ==, 0);
  g_assert_cmpuint (t[3].busy, ==, 60);
}

static void
test_meminfo (void)
{
  guint64 v = 0;
  const char *text = "MemTotal:        5588736 kB\nMemAvailable:    2410984 kB\nSwapTotal: 0 kB\n";

  g_assert_true (load_meminfo_get (text, "MemTotal", &v));
  g_assert_cmpuint (v, ==, 5588736ull * 1024);
  g_assert_true (load_meminfo_get (text, "SwapTotal", &v));
  g_assert_cmpuint (v, ==, 0);
  g_assert_false (load_meminfo_get (text, "Mem", &v));
  g_assert_false (load_meminfo_get (text, "Cached", &v));
  g_assert_false (load_meminfo_get (NULL, "MemTotal", &v));
}

static void
test_net (void)
{
  g_autofree char *root = fixture ();
  g_autofree char *path = g_build_filename (root, "proc/net/dev", NULL);
  g_autofree char *text = NULL;
  guint64 rx = 0, tx = 0;

  g_assert_false (load_net_counted ("lo"));
  g_assert_false (load_net_counted ("docker0"));
  g_assert_false (load_net_counted ("veth1a2b"));
  g_assert_false (load_net_counted ("rmnet_ipa0"));
  g_assert_true (load_net_counted ("wlan0"));
  g_assert_true (load_net_counted ("rmnet_data0"));
  g_assert_true (load_net_counted ("usb0"));
  g_assert_true (g_file_get_contents (path, &text, NULL, NULL));
  load_parse_net_dev (text, &rx, &tx);
  /* wlan0 and rmnet_data0 */
  g_assert_cmpuint (rx, ==, 734003200ull + 104857600ull);
  g_assert_cmpuint (tx, ==, 52428800ull + 10485760ull);
  load_parse_net_dev (NULL, &rx, &tx);
  g_assert_cmpuint (rx, ==, 0);
}

static void
test_disks (void)
{
  g_autofree char *text = NULL;
  guint64 read = 0, written = 0;

  use_fixture ();
  g_assert_true (load_disk_counted ("sda"));
  g_assert_true (load_disk_counted ("mmcblk0"));
  /* a partition, the eMMC's boot area, a loop, zram, device mapper, and a disk that is not there */
  g_assert_false (load_disk_counted ("sda1"));
  g_assert_false (load_disk_counted ("mmcblk0boot0"));
  g_assert_false (load_disk_counted ("mmcblk0rpmb"));
  g_assert_false (load_disk_counted ("loop0"));
  g_assert_false (load_disk_counted ("zram0"));
  g_assert_false (load_disk_counted ("dm-0"));
  g_assert_false (load_disk_counted ("sdz"));
  text = load_read ("/proc/diskstats");
  load_parse_diskstats (text, &read, &written);
  g_assert_cmpuint (read, ==, (6000000ull + 200000ull) * 512);
  g_assert_cmpuint (written, ==, (4000000ull + 800ull) * 512);
}

static void
test_core_names (void)
{
  g_assert_cmpstr (load_core_name (0x41, 0xd05), ==, "Cortex-A55");
  g_assert_cmpstr (load_core_name (0x53, 0x003), ==, "Exynos M4");
  g_assert_null (load_core_name (0x41, 0xfff));
  g_assert_null (load_core_name (0, 0));
}

static void
test_clusters (void)
{
  g_autoptr(LoadSampler) sampler = NULL;
  const LoadCluster *c;
  guint n = 0;

  use_fixture ();
  sampler = load_sampler_new ();
  g_assert_cmpint (load_sampler_n_cpus (sampler), ==, 8);
  c = load_sampler_clusters (sampler, &n);
  g_assert_cmpuint (n, ==, 3);
  g_assert_cmpuint (c[0].cpus->len, ==, 4);
  g_assert_cmpint (c[0].kind, ==, LOAD_CLUSTER_EFFICIENCY);
  g_assert_cmpstr (c[0].core_name, ==, "Cortex-A55");
  g_assert_cmpint (c[0].max_khz, ==, 1950000);
  g_assert_cmpuint (c[1].cpus->len, ==, 2);
  g_assert_cmpint (g_array_index (c[1].cpus, int, 0), ==, 4);
  g_assert_cmpint (c[1].kind, ==, LOAD_CLUSTER_PERFORMANCE);
  g_assert_cmpstr (c[1].core_name, ==, "Cortex-A75");
  g_assert_cmpint (c[2].kind, ==, LOAD_CLUSTER_PRIME);
  g_assert_cmpstr (c[2].core_name, ==, "Exynos M4");
  g_assert_cmpint (load_sampler_cluster_of (sampler, 0), ==, 0);
  g_assert_cmpint (load_sampler_cluster_of (sampler, 5), ==, 1);
  g_assert_cmpint (load_sampler_cluster_of (sampler, 7), ==, 2);
}

/* two policies alike (a computer's one per core) are one cluster, with no name */
static void
test_one_cluster (void)
{
  g_autofree char *tmp = copy_fixture ();
  g_autoptr(LoadSampler) sampler = NULL;
  const LoadCluster *c;
  guint n = 0;
  char *cpuinfo = g_strdup ("");

  for (int i = 0; i < 8; i++)
    {
      char *next = g_strdup_printf ("%sprocessor\t: %d\nCPU implementer\t: 0x41\nCPU part\t: 0xd05\n\n", cpuinfo, i);

      g_free (cpuinfo);
      cpuinfo = next;
    }
  put (tmp, "proc/cpuinfo", cpuinfo);
  g_free (cpuinfo);
  put (tmp, "sys/devices/system/cpu/cpufreq/policy4/cpuinfo_max_freq", "1950000\n");
  put (tmp, "sys/devices/system/cpu/cpufreq/policy6/cpuinfo_max_freq", "1950000\n");
  sampler = load_sampler_new ();
  c = load_sampler_clusters (sampler, &n);
  g_assert_cmpuint (n, ==, 1);
  g_assert_cmpuint (c[0].cpus->len, ==, 8);
  g_assert_cmpint (c[0].kind, ==, LOAD_CLUSTER_ONLY);
  remove_tree (tmp);
}

static void
test_sample (void)
{
  g_autofree char *tmp = copy_fixture ();
  g_autoptr(LoadSampler) sampler = load_sampler_new ();
  g_autofree char *stat = NULL;
  LoadSample s;

  /* the first sample: sizes and totals, no loads or rates yet */
  load_sampler_sample (sampler, 1000000, &s);
  g_assert_true (isnan (s.cpu_total));
  g_assert_true (isnan (s.cpu[0]));
  g_assert_true (isnan (s.net_rx_rate));
  g_assert_cmpuint (s.mem_total, ==, 5588736ull * 1024);
  g_assert_cmpuint (s.mem_used, ==, (5588736ull - 2410984ull) * 1024);
  g_assert_cmpuint (s.mem_cache, ==, (12288ull + 1904640ull) * 1024);
  g_assert_cmpuint (s.swap_total, ==, 2097148ull * 1024);
  g_assert_cmpuint (s.swap_used, ==, (2097148ull - 1572860ull) * 1024);
  g_assert_true (s.zram);
  g_assert_cmpuint (s.zram_stored, ==, 536870912);
  g_assert_cmpuint (s.zram_compressed, ==, 134217728);
  g_assert_cmpuint (s.zram_memory, ==, 142606336);
  g_assert_cmpuint (s.net_rx_total, ==, 734003200ull + 104857600ull);

  /* two seconds later: core 0 busy 300 jiffies of 400, core 7 all 400 idle, the others unchanged (offline) */
  stat = g_strdup ("cpu  12700 10 6000 58600 1150 575 565 0 0 0\n"
                   "cpu0 1300 0 500 8100 100 50 50 0 0 0\n"
                   "cpu1 900 0 400 8300 50 25 25 0 0 0\n"
                   "cpu2 800 0 300 8700 100 50 50 0 0 0\n"
                   "cpu3 700 0 300 8800 100 50 50 0 0 0\n"
                   "cpu4 2000 10 1000 6000 200 100 90 0 0 0\n"
                   "cpu5 1500 0 800 7300 200 100 100 0 0 0\n"
                   "cpu6 3000 0 1500 5000 300 100 100 0 0 0\n"
                   "cpu7 2500 0 1200 6400 100 100 100 0 0 0\n"
                   "btime 1798000000\n");
  put (tmp, "proc/stat", stat);
  put (tmp, "proc/net/dev", "Inter-|\n face |\n wlan0: 734005248 1 0 0 0 0 0 0 52429824 1 0 0 0 0 0 0\n"
                            "rmnet_data0: 104857600 1 0 0 0 0 0 0 10485760 1 0 0 0 0 0 0\n");
  put (tmp, "sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq", "1950000\n");
  load_sampler_sample (sampler, 3000000, &s);
  g_assert_cmpfloat_with_epsilon (s.cpu[0], 75.0, 1e-9);
  g_assert_cmpfloat_with_epsilon (s.cpu[7], 0.0, 1e-9);
  /* no time on a core: no load */
  g_assert_true (isnan (s.cpu[1]));
  /* all of them: 300 of 800 */
  g_assert_cmpfloat_with_epsilon (s.cpu_total, 37.5, 1e-9);
  /* 2048 bytes received and 1024 sent in two seconds */
  g_assert_cmpfloat_with_epsilon (s.net_rx_rate, 1024.0, 1e-9);
  g_assert_cmpfloat_with_epsilon (s.net_tx_rate, 512.0, 1e-9);
  g_assert_cmpfloat_with_epsilon (s.disk_read_rate, 0.0, 1e-9);
  {
    guint n;
    const LoadCluster *c = load_sampler_clusters (sampler, &n);

    g_assert_cmpint (c[0].cur_khz, ==, 1950000);
    g_assert_cmpint (c[1].cur_khz, ==, 1053000);
  }

  /* after a pause: no loads or rates again on the first sample */
  load_sampler_reset (sampler);
  load_sampler_sample (sampler, 60000000, &s);
  g_assert_true (isnan (s.cpu_total));
  g_assert_true (isnan (s.disk_write_rate));
  remove_tree (tmp);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/load-sys/root", test_root);
  g_test_add_func ("/load-sys/parse-stat", test_parse_stat);
  g_test_add_func ("/load-sys/meminfo", test_meminfo);
  g_test_add_func ("/load-sys/net", test_net);
  g_test_add_func ("/load-sys/disks", test_disks);
  g_test_add_func ("/load-sys/core-names", test_core_names);
  g_test_add_func ("/load-sys/clusters", test_clusters);
  g_test_add_func ("/load-sys/one-cluster", test_one_cluster);
  g_test_add_func ("/load-sys/sample", test_sample);
  return g_test_run ();
}
