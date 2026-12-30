/* Load's process table (load-procs.h). What GNOME System Monitor's proctable.cpp gets from libgtop, read here from
 * /proc itself: the same values, worked out the same way (the CPU percentage, the Memory column).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-procs.h"
#include "load-sys.h"

#include <errno.h>
#include <math.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>

struct _LoadProcs {
  GHashTable *table;            /* pid -> LoadProc */
  GHashTable *users;            /* uid -> name */
  GPtrArray  *list;
  guint       scan;
  gboolean    divide;
  guint64     prev_total;       /* /proc/stat's jiffies of all cores at the last scan */
  guint64     total_delta;
  gint64      boot_time;
  long        ticks;
  long        page_size;
  int         n_cpus;
};

static void
proc_free (gpointer data)
{
  LoadProc *proc = data;

  g_free (proc->user);
  g_free (proc->name);
  g_free (proc->cmdline);
  g_free (proc);
}

LoadProcs *
load_procs_new (void)
{
  LoadProcs *self = g_new0 (LoadProcs, 1);

  self->table = g_hash_table_new_full (NULL, NULL, NULL, proc_free);
  self->users = g_hash_table_new_full (NULL, NULL, NULL, g_free);
  self->list = g_ptr_array_new ();
  self->divide = TRUE;
  self->ticks = sysconf (_SC_CLK_TCK);
  if (self->ticks <= 0)
    self->ticks = 100;
  self->page_size = sysconf (_SC_PAGESIZE);
  if (self->page_size <= 0)
    self->page_size = 4096;
  self->n_cpus = 1;
  return self;
}

void
load_procs_free (LoadProcs *self)
{
  if (!self)
    return;
  g_hash_table_unref (self->table);
  g_hash_table_unref (self->users);
  g_ptr_array_unref (self->list);
  g_free (self);
}

void
load_procs_set_divide (LoadProcs *self, gboolean divide)
{
  self->divide = divide;
}

LoadProc *
load_procs_get (LoadProcs *self, int pid)
{
  return g_hash_table_lookup (self->table, GINT_TO_POINTER (pid));
}

guint
load_procs_count (LoadProcs *self)
{
  return g_hash_table_size (self->table);
}

GPtrArray *
load_procs_list (LoadProcs *self)
{
  return self->list;
}

gint64
load_procs_boot_time (LoadProcs *self)
{
  return self->boot_time;
}

long
load_procs_ticks (LoadProcs *self)
{
  return self->ticks;
}

int
load_procs_n_cpus (LoadProcs *self)
{
  return self->n_cpus;
}

gint64
load_proc_start_time (LoadProcs *self, const LoadProc *proc)
{
  return self->boot_time + (gint64) (proc->start_ticks / (guint64) self->ticks);
}

/* ---- reading one process -------------------------------------------------------------------------------------- */

gboolean
load_parse_proc_stat (const char *text, LoadProc *proc)
{
  const char *open, *close, *p;
  char *end;
  guint64 field[22];

  /* "PID (NAME) S PPID ...": the name can have spaces and brackets of its own, so it ends at the last ")" */
  if (!text || !(open = strchr (text, '(')) || !(close = strrchr (text, ')')) || close < open)
    return FALSE;
  g_free (proc->name);
  proc->name = g_strndup (open + 1, close - open - 1);
  p = close + 1;
  while (*p == ' ')
    p++;
  if (!*p)
    return FALSE;
  proc->state = *p++;
  /* after the state: ppid pgrp session tty_nr tpgid flags minflt cminflt majflt cmajflt utime stime cutime cstime
   * priority nice num_threads itrealvalue starttime vsize rss */
  for (int i = 0; i < 21; i++, p = end)
    {
      gint64 v = g_ascii_strtoll (p, &end, 10);

      if (end == p)
        return FALSE;
      field[i] = (guint64) v;
    }
  proc->ppid = (int) (gint64) field[0];
  proc->cpu_ticks = field[10] + field[11];
  proc->priority = (int) (gint64) field[14];
  proc->nice = (int) (gint64) field[15];
  proc->threads = (int) (gint64) field[16];
  proc->start_ticks = field[18];
  proc->vsize = field[19];
  return TRUE;
}

/* the user's name: from the root's /etc/passwd when the root is a fixture tree, else the system's */
static const char *
user_name (LoadProcs *self, guint uid)
{
  char *name = g_hash_table_lookup (self->users, GUINT_TO_POINTER (uid));

  if (name)
    return name;
  if (strcmp (load_root_get (), "/"))
    {
      g_autofree char *passwd = load_read ("/etc/passwd");
      g_auto(GStrv) lines = g_strsplit (passwd ? passwd : "", "\n", -1);

      for (char **line = lines; *line && !name; line++)
        {
          g_auto(GStrv) f = g_strsplit (*line, ":", 4);

          if (g_strv_length (f) >= 3 && strtoul (f[2], NULL, 10) == uid && *f[0])
            name = g_strdup (f[0]);
        }
    }
  else
    {
      struct passwd pw, *result = NULL;
      char buffer[4096];

      if (getpwuid_r (uid, &pw, buffer, sizeof buffer, &result) == 0 && result && result->pw_name)
        name = g_strdup (result->pw_name);
    }
  if (!name)
    name = g_strdup_printf ("%u", uid);
  g_hash_table_insert (self->users, GUINT_TO_POINTER (uid), name);
  return name;
}

static gboolean
read_uid (int pid, guint *uid)
{
  g_autofree char *status = load_readf ("/proc/%d/status", pid);
  const char *line = status ? strstr (status, "\nUid:") : NULL;
  unsigned real, effective;

  /* Uid: real effective saved filesystem; the effective one is whose the process is, as ps and GNOME show it */
  if (!line || sscanf (line + 5, "%u %u", &real, &effective) != 2)
    return FALSE;
  *uid = effective;
  return TRUE;
}

static char *
read_cmdline (int pid)
{
  g_autofree char *path = NULL, *full = NULL;
  char *text = NULL;
  gsize length = 0;

  path = g_strdup_printf ("/proc/%d/cmdline", pid);
  full = load_path (path);
  if (!g_file_get_contents (full, &text, &length, NULL))
    return g_strdup ("");
  /* the arguments are NUL-separated, the last one ended by a NUL too */
  while (length > 0 && text[length - 1] == '\0')
    length--;
  for (gsize i = 0; i < length; i++)
    if (text[i] == '\0' || text[i] == '\n')
      text[i] = ' ';
  text[length] = '\0';
  if (!g_utf8_validate (text, -1, NULL))
    {
      char *valid = g_utf8_make_valid (text, -1);

      g_free (text);
      return valid;
    }
  return text;
}

/* the kernel keeps 15 letters of a program's name; the command's first word has it whole */
static void
full_name (LoadProc *proc)
{
  g_autofree char *first = NULL, *base = NULL;
  const char *space;

  if (!proc->name || strlen (proc->name) < 15 || !proc->cmdline || !*proc->cmdline)
    return;
  space = strchr (proc->cmdline, ' ');
  first = space ? g_strndup (proc->cmdline, space - proc->cmdline) : g_strdup (proc->cmdline);
  base = g_path_get_basename (first);
  if (g_str_has_prefix (base, proc->name) && strlen (base) > strlen (proc->name))
    {
      g_free (proc->name);
      proc->name = g_steal_pointer (&base);
    }
}

static void
read_memory (LoadProcs *self, int pid, LoadProc *proc)
{
  g_autofree char *statm = load_readf ("/proc/%d/statm", pid);
  unsigned long long size, resident, shared;

  if (statm && sscanf (statm, "%llu %llu %llu", &size, &resident, &shared) == 3)
    {
      proc->resident = (guint64) resident * (guint64) self->page_size;
      proc->shared = (guint64) shared * (guint64) self->page_size;
    }
  else
    proc->resident = proc->shared = 0;
  proc->memory = proc->resident > proc->shared ? proc->resident - proc->shared : 0;
}

/* /proc/stat's jiffies of all cores, its boot time and the number of cores online */
static void
read_stat (LoadProcs *self, guint64 *total)
{
  g_autofree char *stat = load_read ("/proc/stat");
  g_autoptr(GArray) times = NULL;
  const char *btime;
  int n = 0;

  for (const char *p = stat; p && (p = strstr (p, "\ncpu")); p++)
    if (g_ascii_isdigit (p[4]))
      n++;
  self->n_cpus = MAX (n, 1);
  times = load_parse_stat (stat, 0);
  *total = g_array_index (times, LoadCpuTimes, 0).total;
  btime = stat ? strstr (stat, "\nbtime ") : NULL;
  if (btime)
    self->boot_time = g_ascii_strtoll (btime + 7, NULL, 10);
}

void
load_procs_refresh (LoadProcs *self, GArray *added, GArray *removed)
{
  g_autofree char *dir = load_path ("/proc");
  g_autoptr(GDir) d = g_dir_open (dir, 0, NULL);
  GHashTableIter iter;
  gpointer key, value;
  const char *entry;
  guint64 total = 0;
  double scale;

  self->scan++;
  read_stat (self, &total);
  self->total_delta = self->prev_total && total > self->prev_total ? total - self->prev_total : 0;
  self->prev_total = total;
  scale = self->divide ? 100.0 : 100.0 * self->n_cpus;

  while (d && (entry = g_dir_read_name (d)))
    {
      g_autofree char *stat = NULL;
      LoadProc fresh = { 0 }, *proc;
      char *end;
      int pid = (int) strtol (entry, &end, 10);
      gboolean is_new;

      if (*end || pid <= 0)
        continue;
      stat = load_readf ("/proc/%d/stat", pid);
      if (!load_parse_proc_stat (stat, &fresh))
        {
          g_free (fresh.name);
          continue;
        }
      proc = load_procs_get (self, pid);
      /* the same PID for another process (the old one went between two scans): a new one */
      if (proc && proc->start_ticks != fresh.start_ticks)
        {
          if (removed)
            g_array_append_val (removed, pid);
          g_hash_table_remove (self->table, GINT_TO_POINTER (pid));
          proc = NULL;
        }
      is_new = proc == NULL;
      if (is_new)
        {
          proc = g_new0 (LoadProc, 1);
          proc->pid = pid;
          proc->cpu = NAN;
          g_hash_table_insert (self->table, GINT_TO_POINTER (pid), proc);
          if (added)
            g_array_append_val (added, pid);
        }
      /* a new program (exec): its command line and owner again */
      if (is_new || g_strcmp0 (proc->name, fresh.name) || (proc->cmdline && !*proc->cmdline && !proc->kernel))
        {
          guint uid = 0;

          g_free (proc->cmdline);
          proc->cmdline = read_cmdline (pid);
          if (read_uid (pid, &uid) || is_new)
            {
              proc->uid = uid;
              g_free (proc->user);
              proc->user = g_strdup (user_name (self, uid));
            }
        }
      if (!is_new && self->total_delta > 0 && fresh.cpu_ticks >= proc->cpu_ticks)
        proc->cpu = MIN ((double) (fresh.cpu_ticks - proc->cpu_ticks) * scale / (double) self->total_delta, scale);
      else if (!is_new)
        proc->cpu = 0;
      g_free (proc->name);
      proc->name = g_steal_pointer (&fresh.name);
      proc->ppid = fresh.ppid;
      proc->state = fresh.state;
      proc->cpu_ticks = fresh.cpu_ticks;
      proc->priority = fresh.priority;
      proc->nice = fresh.nice;
      proc->threads = fresh.threads;
      proc->start_ticks = fresh.start_ticks;
      proc->vsize = fresh.vsize;
      /* kernel threads: kthreadd (2) and its children, which have no command line */
      proc->kernel = pid == 2 || (proc->ppid == 2 && !*proc->cmdline);
      full_name (proc);
      read_memory (self, pid, proc);
      proc->seen = self->scan;
    }

  /* the ones gone */
  g_hash_table_iter_init (&iter, self->table);
  while (g_hash_table_iter_next (&iter, &key, &value))
    if (((LoadProc *) value)->seen != self->scan)
      {
        int pid = GPOINTER_TO_INT (key);

        if (removed)
          g_array_append_val (removed, pid);
        g_hash_table_iter_remove (&iter);
      }

  g_ptr_array_set_size (self->list, 0);
  g_hash_table_iter_init (&iter, self->table);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    g_ptr_array_add (self->list, value);
}

/* ---- sorting and filtering ------------------------------------------------------------------------------------ */

gboolean
load_sort_descending (LoadSort sort)
{
  return sort == LOAD_SORT_CPU || sort == LOAD_SORT_MEMORY || sort == LOAD_SORT_CPU_TIME;
}

static int
cmp_double (double a, double b)
{
  /* (no value yet: the least) */
  if (isnan (a))
    a = -1;
  if (isnan (b))
    b = -1;
  return a < b ? -1 : a > b;
}

#define CMP(a, b) ((a) < (b) ? -1 : (a) > (b))

int
load_proc_compare (const LoadProc *a, const LoadProc *b, LoadSort sort, gboolean descending)
{
  int r = 0;

  switch (sort)
    {
    case LOAD_SORT_NAME:
      {
        g_autofree char *x = g_utf8_casefold (a->name ? a->name : "", -1);
        g_autofree char *y = g_utf8_casefold (b->name ? b->name : "", -1);

        r = g_utf8_collate (x, y);
      }
      break;
    case LOAD_SORT_CPU:
      r = cmp_double (a->cpu, b->cpu);
      break;
    case LOAD_SORT_MEMORY:
      r = CMP (a->memory, b->memory);
      break;
    case LOAD_SORT_PID:
      r = 0;
      break;
    case LOAD_SORT_USER:
      r = g_strcmp0 (a->user, b->user);
      break;
    case LOAD_SORT_STATUS:
      r = CMP (a->state, b->state);
      break;
    case LOAD_SORT_CPU_TIME:
      r = CMP (a->cpu_ticks, b->cpu_ticks);
      break;
    case LOAD_SORT_PRIORITY:
      /* by the nice value: the highest priority first */
      r = CMP (a->nice, b->nice);
      break;
    default:
      break;
    }
  if (r == 0)
    r = CMP (a->pid, b->pid);
  return descending ? -r : r;
}

gboolean
load_proc_active (const LoadProc *proc)
{
  return proc->state == 'R' || (!isnan (proc->cpu) && proc->cpu > 0);
}

gboolean
load_proc_matches (const LoadProc *proc, LoadShow show, guint my_uid, const char *query)
{
  if (show == LOAD_SHOW_MINE && proc->uid != my_uid)
    return FALSE;
  if (show == LOAD_SHOW_ACTIVE && !load_proc_active (proc))
    return FALSE;
  if (!query || !*query)
    return TRUE;
  {
    char pid[16];
    g_autofree char *name = g_utf8_casefold (proc->name ? proc->name : "", -1);
    g_autofree char *user = g_utf8_casefold (proc->user ? proc->user : "", -1);
    g_autofree char *cmdline = g_utf8_casefold (proc->cmdline ? proc->cmdline : "", -1);

    g_snprintf (pid, sizeof pid, "%d", proc->pid);
    return strstr (name, query) || strstr (user, query) || strstr (cmdline, query) || !strcmp (pid, query);
  }
}

/* ---- the details ---------------------------------------------------------------------------------------------- */

void
load_proc_read_details (int pid, LoadProcDetails *details)
{
  g_autofree char *wchan = load_readf ("/proc/%d/wchan", pid);
  g_autofree char *cgroup = load_readf ("/proc/%d/cgroup", pid);
  g_autofree char *link = NULL, *exe = NULL;

  memset (details, 0, sizeof *details);
  if (wchan && *g_strstrip (wchan) && strcmp (wchan, "0"))
    details->wchan = g_steal_pointer (&wchan);
  /* "0::/user.slice/user-1000.slice/...": cgroup v2's one line, or v1's lines with the systemd one */
  if (cgroup)
    {
      g_auto(GStrv) lines = g_strsplit (g_strstrip (cgroup), "\n", -1);

      for (char **line = lines; *line && !details->cgroup; line++)
        {
          const char *v1 = strstr (*line, ":name=systemd:");

          /* (the path itself may have a colon) */
          if (g_str_has_prefix (*line, "0::"))
            details->cgroup = g_strdup (*line + 3);
          else if (v1)
            details->cgroup = g_strdup (v1 + strlen (":name=systemd:"));
        }
    }
  link = g_strdup_printf ("/proc/%d/exe", pid);
  exe = load_path (link);
  details->exe = g_file_read_link (exe, NULL);
}

void
load_proc_details_clear (LoadProcDetails *details)
{
  g_clear_pointer (&details->wchan, g_free);
  g_clear_pointer (&details->cgroup, g_free);
  g_clear_pointer (&details->exe, g_free);
}
