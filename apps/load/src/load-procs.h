/* load-procs: the processes, as GNOME System Monitor's process list has them, read from /proc under the root
 * (load-sys.h): each one's name, user, status, CPU (since the scan before), memory, priority, times and command line.
 *
 * A LoadProcs keeps every process seen in the last scan; load_procs_refresh scans again and says which processes came
 * and which went. No GTK here: the tests run it on fixture trees. */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef struct {
  int      pid, ppid;
  guint    uid;
  char    *user;                /* the user's name, or the uid as a number */
  char    *name;                /* the program's name: its command's, as long as the kernel's 15 letters allow more */
  char    *cmdline;             /* the arguments joined by spaces; "" for a kernel thread */
  char     state;               /* /proc's: R S D T t Z X I ... */
  int      nice, priority, threads;
  guint64  cpu_ticks;           /* user and system time, clock ticks */
  guint64  start_ticks;         /* when it started, clock ticks since the system did */
  guint64  vsize, resident, shared;     /* bytes */
  guint64  memory;              /* what GNOME's Memory column shows: resident less shared */
  double   cpu;                 /* percent since the last scan, NAN on the first scan it is in */
  /* (the scan's) */
  guint    seen;
  gboolean kernel;              /* a kernel thread */
} LoadProc;

typedef struct _LoadProcs LoadProcs;

LoadProcs *load_procs_new          (void);
void       load_procs_free         (LoadProcs *self);
G_DEFINE_AUTOPTR_CLEANUP_FUNC (LoadProcs, load_procs_free)

/* "Divide CPU usage by the number of cores" (GNOME's Solaris mode, on by default): a process busy on one core of eight
 * shows 12.5 %; off, it shows 100 % */
void       load_procs_set_divide   (LoadProcs *self, gboolean divide);
/* Scans /proc. `added` and `removed` (GArray of int, may be NULL) get the PIDs that came and went since the last
 * scan; every process still there has its values new. */
void       load_procs_refresh      (LoadProcs *self, GArray *added, GArray *removed);
LoadProc  *load_procs_get          (LoadProcs *self, int pid);
guint      load_procs_count        (LoadProcs *self);
/* the processes, in no order (the array and the processes belong to the LoadProcs until the next refresh) */
GPtrArray *load_procs_list         (LoadProcs *self);
/* when the system started (seconds since the epoch, /proc/stat's btime) and the clock ticks per second */
gint64     load_procs_boot_time    (LoadProcs *self);
long       load_procs_ticks        (LoadProcs *self);
/* the number of cores the CPU percentages are worked out with */
int        load_procs_n_cpus       (LoadProcs *self);

/* when a process started, seconds since the epoch */
gint64     load_proc_start_time    (LoadProcs *self, const LoadProc *proc);

/* ---- sorting and filtering, as the list does ------------------------------------------------------------------ */

typedef enum {
  LOAD_SORT_NAME,
  LOAD_SORT_CPU,
  LOAD_SORT_MEMORY,
  LOAD_SORT_PID,
  LOAD_SORT_USER,
  LOAD_SORT_STATUS,
  LOAD_SORT_CPU_TIME,
  LOAD_SORT_PRIORITY,
  LOAD_N_SORTS
} LoadSort;

/* which processes show: the user's own (GNOME's default), all, or only the active ones (running, or busy since the
 * last scan) */
typedef enum {
  LOAD_SHOW_MINE,
  LOAD_SHOW_ALL,
  LOAD_SHOW_ACTIVE,
} LoadShow;

/* <0, 0, >0 as `a` comes before `b`; descending turns the key's order round, ties go by PID */
int        load_proc_compare       (const LoadProc *a, const LoadProc *b, LoadSort sort, gboolean descending);
/* whether the sort's natural direction is descending (the numbers: the biggest first, as GNOME's) */
gboolean   load_sort_descending    (LoadSort sort);
/* whether `proc` shows: `query` (casefolded, NULL or "" for none) is found in its name, user or command line, or is
 * its PID */
gboolean   load_proc_matches       (const LoadProc *proc, LoadShow show, guint my_uid, const char *query);
/* whether it is active, as LOAD_SHOW_ACTIVE means */
gboolean   load_proc_active        (const LoadProc *proc);

/* ---- what the details sheet adds -------------------------------------------------------------------------------- */

typedef struct {
  char *wchan;                  /* where in the kernel it waits ("do_epoll_wait"), NULL when it runs or is not known */
  char *cgroup;                 /* its control group ("/user.slice/..."), NULL when not known */
  char *exe;                    /* its program's path, NULL when not readable */
} LoadProcDetails;

void       load_proc_read_details  (int pid, LoadProcDetails *details);
void       load_proc_details_clear (LoadProcDetails *details);

/* /proc/PID/stat's fields after the name, for the tests: FALSE when the text is not such a line */
gboolean   load_parse_proc_stat    (const char *text, LoadProc *proc);

G_END_DECLS
