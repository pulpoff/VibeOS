/* The thread that draws a page, kept off the phone's small processor cores.
 *
 * WebKit puts every picture of a page together in a thread of its own, one per web process. It is busy about a quarter
 * of the time, so the scheduler has it on the small cores. On a page with many layers some pictures need several times
 * the work of the others, 11 ms on a small core of the POCO X3 NFC, and a 120 Hz screen gives them 8.3: a fifth to a
 * third of the frames of a flung news page came late. The thread gets a least utilisation (uclamp) just over what a
 * small core can do, and the scheduler takes a big one for it. The clamp counts only while the thread runs: a page that
 * stands still costs nothing more. */
#include "nb.h"

#include <errno.h>
#include <linux/sched.h>
#include <linux/sched/types.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

/* a page's web process makes the thread soon after the page's first answer came */
#define THREADS_AFTER_MS 400

static guint threads_id;

/* a little over the capacity of the smallest cores (1024: the largest), 0 when all are alike or the kernel says none */
static guint
least_utilisation (void)
{
  static guint least = G_MAXUINT;
  if (least != G_MAXUINT)
    return least;
  guint smallest = G_MAXUINT, largest = 0;
  for (guint i = 0;; i++) {
    g_autofree char *path = g_strdup_printf ("/sys/devices/system/cpu/cpu%u/cpu_capacity", i);
    g_autofree char *text = NULL;
    if (!g_file_get_contents (path, &text, NULL, NULL))
      break;
    guint capacity = (guint) g_ascii_strtoull (text, NULL, 10);
    smallest = MIN (smallest, capacity);
    largest = MAX (largest, capacity);
  }
  least = smallest < largest ? smallest + smallest / 16 : 0;
  return least;
}

static gboolean
named (const char *dir, const char *name)
{
  g_autofree char *path = g_build_filename (dir, "comm", NULL);
  g_autofree char *comm = NULL;
  /* the kernel keeps 15 letters of a name: a process has the first ones, a thread of WebKit's the last ones */
  return g_file_get_contents (path, &comm, NULL, NULL) && strstr (g_strchomp (comm), name);
}

static void
clamp_threads (const char *pid, guint least)
{
  g_autofree char *process = g_build_filename ("/proc", pid, NULL);
  if (!named (process, "WebKitWebProces"))
    return;
  g_autofree char *tasks = g_build_filename (process, "task", NULL);
  g_autoptr (GDir) dir = g_dir_open (tasks, 0, NULL);
  const char *tid;
  while (dir && (tid = g_dir_read_name (dir))) {
    g_autofree char *task = g_build_filename (tasks, tid, NULL);
    if (!named (task, "Compositor"))
      continue;
    struct sched_attr attr = { .size = sizeof attr,
                               .sched_flags = SCHED_FLAG_KEEP_ALL | SCHED_FLAG_UTIL_CLAMP_MIN,
                               .sched_util_min = least };
    if (syscall (SYS_sched_setattr, (pid_t) g_ascii_strtoll (tid, NULL, 10), &attr, 0) != 0)
      g_debug ("%s: no least utilisation: %s", task, g_strerror (errno));
  }
}

static gboolean
on_threads (gpointer data)
{
  threads_id = 0;
  guint least = least_utilisation ();
  /* the web processes are in the browser's own control group */
  g_autofree char *group = NULL, *procs = NULL;
  if (!least || !g_file_get_contents ("/proc/self/cgroup", &group, NULL, NULL) || !g_str_has_prefix (group, "0::"))
    return G_SOURCE_REMOVE;
  g_strchomp (group);
  g_autofree char *path = g_build_filename ("/sys/fs/cgroup", group + strlen ("0::"), "cgroup.procs", NULL);
  if (!g_file_get_contents (path, &procs, NULL, NULL))
    return G_SOURCE_REMOVE;
  g_auto (GStrv) pids = g_strsplit (g_strchomp (procs), "\n", -1);
  for (char **pid = pids; *pid; pid++)
    clamp_threads (*pid, least);
  return G_SOURCE_REMOVE;
}

/* a page came: its web process may be a new one */
void
nb_threads_check (void)
{
  if (!threads_id)
    threads_id = g_timeout_add (THREADS_AFTER_MS, on_threads, NULL);
}
