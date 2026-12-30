/* The process list's reader (load-procs.h), on the fixture tree of a phone, and on this system's own /proc */
#include "load-procs.h"
#include "load-sys.h"
#include "load-icons.h"

#include <math.h>
#include <string.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static char *
fixture (void)
{
  return g_build_filename (g_getenv ("LOAD_FIXTURES"), "phone", NULL);
}

static char *
copy_fixture (void)
{
  g_autofree char *root = fixture ();
  char *tmp = g_dir_make_tmp ("load-procs-XXXXXX", NULL);
  g_autofree char *command = g_strdup_printf ("cp -a '%s'/. '%s'", root, tmp);

  g_assert_nonnull (tmp);
  g_autofree char *gone = g_build_filename (tmp, "proc/1700", NULL);

  g_assert_cmpint (system (command), ==, 0);
  /* a process's directory without its files: it went while the scan read /proc */
  g_assert_cmpint (g_mkdir_with_parents (gone, 0755), ==, 0);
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
test_parse (void)
{
  LoadProc p = { 0 };

  g_assert_true (load_parse_proc_stat ("1400 (Web Content) x) S 1300 1400 1400 0 -1 4194560 100 0 0 0 12000 2000 0 0 "
                                       "25 5 30 0 4000 2600000000 1000 0 0", &p));
  g_assert_cmpstr (p.name, ==, "Web Content) x");
  g_assert_cmpint (p.state, ==, 'S');
  g_assert_cmpint (p.ppid, ==, 1300);
  g_assert_cmpuint (p.cpu_ticks, ==, 14000);
  g_assert_cmpint (p.priority, ==, 25);
  g_assert_cmpint (p.nice, ==, 5);
  g_assert_cmpint (p.threads, ==, 30);
  g_assert_cmpuint (p.start_ticks, ==, 4000);
  g_assert_cmpuint (p.vsize, ==, 2600000000ull);
  /* a nice value below zero */
  g_assert_true (load_parse_proc_stat ("9 (x) R 1 1 1 0 -1 0 0 0 0 0 1 1 0 0 0 -20 1 0 5 0 0", &p));
  g_assert_cmpint (p.nice, ==, -20);
  g_assert_false (load_parse_proc_stat ("9 (x) R 1 2 3", &p));
  g_assert_false (load_parse_proc_stat ("garbage", &p));
  g_assert_false (load_parse_proc_stat (NULL, &p));
  g_free (p.name);
}

static void
test_fixture (void)
{
  g_autofree char *tmp = copy_fixture ();
  g_autoptr(LoadProcs) procs = load_procs_new ();
  g_autoptr(GArray) added = g_array_new (FALSE, FALSE, sizeof (int));
  g_autoptr(GArray) removed = g_array_new (FALSE, FALSE, sizeof (int));
  guint64 page = (guint64) sysconf (_SC_PAGESIZE);
  LoadProc *p;

  load_procs_refresh (procs, added, removed);
  /* nine processes (1700 has no stat: it went while /proc was read) */
  g_assert_cmpuint (load_procs_count (procs), ==, 9);
  g_assert_cmpuint (added->len, ==, 9);
  g_assert_cmpuint (removed->len, ==, 0);
  g_assert_cmpint (load_procs_n_cpus (procs), ==, 8);
  g_assert_cmpint (load_procs_boot_time (procs), ==, 1798000000);
  g_assert_null (load_procs_get (procs, 1700));

  p = load_procs_get (procs, 1200);
  g_assert_nonnull (p);
  g_assert_cmpstr (p->name, ==, "gnome-shell");
  g_assert_cmpstr (p->user, ==, "user");
  g_assert_cmpuint (p->uid, ==, 1000);
  g_assert_cmpint (p->state, ==, 'R');
  g_assert_cmpstr (p->cmdline, ==, "/usr/bin/gnome-shell");
  g_assert_cmpint (p->threads, ==, 24);
  g_assert_cmpuint (p->resident, ==, 76800 * page);
  g_assert_cmpuint (p->shared, ==, 25600 * page);
  /* GNOME's Memory column: resident less shared */
  g_assert_cmpuint (p->memory, ==, (76800 - 25600) * page);
  /* no CPU on the first scan */
  g_assert_true (isnan (p->cpu));
  g_assert_false (p->kernel);
  g_assert_cmpint (load_proc_start_time (procs, p), ==, 1798000000 + 2000 / load_procs_ticks (procs));

  /* the user from the fixture's /etc/passwd, a user with no name as a number */
  g_assert_cmpstr (load_procs_get (procs, 1)->user, ==, "root");
  g_assert_cmpstr (load_procs_get (procs, 640)->user, ==, "messagebus");
  g_assert_cmpstr (load_procs_get (procs, 640)->cmdline, ==, "/usr/bin/dbus-daemon --system --address=systemd:");
  /* kernel threads: kthreadd and its children without a command line */
  g_assert_true (load_procs_get (procs, 2)->kernel);
  g_assert_true (load_procs_get (procs, 57)->kernel);
  g_assert_cmpstr (load_procs_get (procs, 57)->cmdline, ==, "");
  /* the kernel's 15 letters: the whole name from the command line */
  g_assert_cmpstr (load_procs_get (procs, 1600)->name, ==, "tracker-extract-3");
  g_assert_cmpstr (load_procs_get (procs, 1400)->name, ==, "Web Content) x");
  g_assert_cmpint (load_procs_get (procs, 1500)->state, ==, 'T');

  /* the next scan, one second (8 cores: 800 jiffies) later: gnome-shell used 100 of them, the clock is gone, a new
   * process came, and PID 1300 is another process's now */
  put (tmp, "proc/stat", "cpu  12500 10 6000 58800 1150 575 565 0 0 0\ncpu0 1 0 0 1 0 0 0 0 0 0\n"
                         "cpu1 1 0 0 1 0 0 0 0 0 0\ncpu2 1 0 0 1 0 0 0 0 0 0\ncpu3 1 0 0 1 0 0 0 0 0 0\n"
                         "cpu4 1 0 0 1 0 0 0 0 0 0\ncpu5 1 0 0 1 0 0 0 0 0 0\ncpu6 1 0 0 1 0 0 0 0 0 0\n"
                         "cpu7 1 0 0 1 0 0 0 0 0 0\nbtime 1798000000\n");
  {
    g_autofree char *stat = NULL;
    g_autofree char *path = g_build_filename (tmp, "proc/1200/stat", NULL);
    g_autofree char *text = NULL;

    g_assert_true (g_file_get_contents (path, &text, NULL, NULL));
    stat = g_strdup (text);
    /* utime 52000 -> 52100 */
    g_assert_nonnull (strstr (stat, " 52000 9000 "));
    memcpy (strstr (stat, " 52000 9000 "), " 52100 9000 ", 12);
    put (tmp, "proc/1200/stat", stat);
  }
  put (tmp, "proc/1300/stat", "1300 (sleep) S 1 1300 1300 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 9000 1000 10 0 0");
  {
    g_autofree char *dir = g_build_filename (tmp, "proc/1800", NULL);

    g_assert_cmpint (g_mkdir_with_parents (dir, 0755), ==, 0);
    put (tmp, "proc/1800/stat", "1800 (vibeos-load) R 1200 1800 1800 0 -1 0 0 0 0 0 5 5 0 0 20 0 3 0 9500 1000 10 "
                                "0 0");
    put (tmp, "proc/1800/status", "Name:\tvibeos-load\nUid:\t1000\t1000\t1000\t1000\n");
    put (tmp, "proc/1800/cmdline", "vibeos-load");
  }
  g_array_set_size (added, 0);
  load_procs_refresh (procs, added, removed);
  g_assert_cmpuint (load_procs_count (procs), ==, 10);
  /* 1300 went and came again (another process), 1800 came */
  g_assert_cmpuint (added->len, ==, 2);
  g_assert_cmpuint (removed->len, ==, 1);
  g_assert_cmpint (g_array_index (removed, int, 0), ==, 1300);
  g_assert_cmpstr (load_procs_get (procs, 1300)->name, ==, "sleep");
  g_assert_true (isnan (load_procs_get (procs, 1300)->cpu));
  /* 100 jiffies of the 800 the cores had: 12.5 %, as GNOME's Solaris mode shows it; the others 0 */
  p = load_procs_get (procs, 1200);
  g_assert_cmpfloat_with_epsilon (p->cpu, 12.5, 1e-9);
  g_assert_cmpfloat_with_epsilon (load_procs_get (procs, 1)->cpu, 0.0, 1e-9);
  g_assert_true (load_proc_active (p));
  g_assert_false (load_proc_active (load_procs_get (procs, 1)));

  /* without dividing by the cores: 100 % of one core */
  load_procs_set_divide (procs, FALSE);
  put (tmp, "proc/stat", "cpu  12600 10 6000 59500 1150 575 565 0 0 0\nbtime 1798000000\n");
  {
    g_autofree char *path = g_build_filename (tmp, "proc/1200/stat", NULL);
    g_autofree char *text = NULL;

    g_assert_true (g_file_get_contents (path, &text, NULL, NULL));
    memcpy (strstr (text, " 52100 9000 "), " 52200 9000 ", 12);
    put (tmp, "proc/1200/stat", text);
  }
  load_procs_refresh (procs, NULL, NULL);
  /* (one "cpu" line: one core counted) */
  g_assert_cmpfloat_with_epsilon (load_procs_get (procs, 1200)->cpu, 12.5, 1e-9);

  /* the details */
  {
    LoadProcDetails d;

    load_proc_read_details (1200, &d);
    g_assert_null (d.wchan);
    g_assert_cmpstr (d.cgroup, ==, "/user.slice/user-1000.slice/session-1.scope");
    load_proc_details_clear (&d);
    load_proc_read_details (1, &d);
    g_assert_cmpstr (d.wchan, ==, "do_epoll_wait");
    g_assert_null (d.exe);
    load_proc_details_clear (&d);
    put (tmp, "proc/1/cgroup", "12:cpu:/x\n1:name=systemd:/init.scope\n");
    load_proc_read_details (1, &d);
    g_assert_cmpstr (d.cgroup, ==, "/init.scope");
    load_proc_details_clear (&d);
  }
  remove_tree (tmp);
}

static LoadProc
make (int pid, const char *name, const char *user, guint uid, double cpu, guint64 memory, int nice, char state)
{
  return (LoadProc) { .pid = pid, .name = (char *) name, .user = (char *) user, .uid = uid, .cpu = cpu,
                      .memory = memory, .nice = nice, .state = state, .cmdline = (char *) "" };
}

static void
test_sort (void)
{
  LoadProc a = make (10, "zebra", "root", 0, 5.0, 100, 0, 'S');
  LoadProc b = make (20, "Apple", "user", 1000, 50.0, 50, -5, 'R');
  LoadProc c = make (30, "apple", "user", 1000, NAN, 50, 19, 'S');

  g_assert_cmpint (load_proc_compare (&a, &b, LOAD_SORT_NAME, FALSE), >, 0);
  g_assert_cmpint (load_proc_compare (&a, &b, LOAD_SORT_NAME, TRUE), <, 0);
  /* the same name in another case: by PID */
  g_assert_cmpint (load_proc_compare (&b, &c, LOAD_SORT_NAME, FALSE), <, 0);
  g_assert_cmpint (load_proc_compare (&a, &b, LOAD_SORT_CPU, TRUE), >, 0);
  /* no CPU yet: below 0 */
  g_assert_cmpint (load_proc_compare (&c, &a, LOAD_SORT_CPU, FALSE), <, 0);
  g_assert_cmpint (load_proc_compare (&a, &b, LOAD_SORT_MEMORY, TRUE), <, 0);
  g_assert_cmpint (load_proc_compare (&b, &c, LOAD_SORT_MEMORY, TRUE), >, 0);
  g_assert_cmpint (load_proc_compare (&a, &b, LOAD_SORT_PID, FALSE), <, 0);
  g_assert_cmpint (load_proc_compare (&a, &b, LOAD_SORT_USER, FALSE), <, 0);
  /* the highest priority first */
  g_assert_cmpint (load_proc_compare (&b, &a, LOAD_SORT_PRIORITY, FALSE), <, 0);
  g_assert_cmpint (load_proc_compare (&c, &a, LOAD_SORT_PRIORITY, FALSE), >, 0);
  g_assert_true (load_sort_descending (LOAD_SORT_CPU));
  g_assert_true (load_sort_descending (LOAD_SORT_MEMORY));
  g_assert_false (load_sort_descending (LOAD_SORT_NAME));
  g_assert_false (load_sort_descending (LOAD_SORT_PID));
}

static void
test_match (void)
{
  LoadProc a = make (1234, "gnome-shell", "user", 1000, 1.0, 1, 0, 'S');
  LoadProc b = make (1, "systemd", "root", 0, 0.0, 1, 0, 'S');

  a.cmdline = (char *) "/usr/bin/gnome-shell --mode=Phosh";
  g_assert_true (load_proc_matches (&a, LOAD_SHOW_MINE, 1000, NULL));
  g_assert_false (load_proc_matches (&b, LOAD_SHOW_MINE, 1000, NULL));
  g_assert_true (load_proc_matches (&b, LOAD_SHOW_ALL, 1000, ""));
  /* active: running or busy since the last scan */
  g_assert_true (load_proc_matches (&a, LOAD_SHOW_ACTIVE, 1000, NULL));
  g_assert_false (load_proc_matches (&b, LOAD_SHOW_ACTIVE, 1000, NULL));
  /* the query is casefolded already: the name, the user, the command line, or the whole PID */
  g_assert_true (load_proc_matches (&a, LOAD_SHOW_ALL, 1000, "shell"));
  g_assert_true (load_proc_matches (&b, LOAD_SHOW_ALL, 1000, "roo"));
  g_assert_true (load_proc_matches (&a, LOAD_SHOW_ALL, 1000, "phosh"));
  g_assert_true (load_proc_matches (&a, LOAD_SHOW_ALL, 1000, "1234"));
  g_assert_false (load_proc_matches (&a, LOAD_SHOW_ALL, 1000, "123"));
  g_assert_false (load_proc_matches (&a, LOAD_SHOW_ALL, 1000, "firefox"));
}

static void
test_icons (void)
{
  LoadProc kernel = make (57, "kworker/0:1", "root", 0, 0, 0, 0, 'I');
  LoadProc other = make (99, "no-such-program-here", "user", 1000, 0, 0, 0, 'S');
  g_autoptr(GIcon) chip = NULL, cog = NULL;
  g_autofree char *k1 = load_program_key ("/usr/bin/vibeos-clock", "--gapplication-service");
  g_autofree char *k2 = load_program_key ("/usr/bin/python3", "/usr/share/foo/Foo.py");
  g_autofree char *k3 = load_program_key ("python3", "-m");

  kernel.kernel = TRUE;
  g_assert_cmpstr (k1, ==, "vibeos-clock");
  g_assert_cmpstr (k2, ==, "foo.py");
  g_assert_cmpstr (k3, ==, "python3");
  chip = load_proc_icon (&kernel);
  g_assert_true (G_IS_THEMED_ICON (chip));
  g_assert_cmpstr (g_themed_icon_get_names (G_THEMED_ICON (chip))[0], ==, "load-chip-symbolic");
  other.cmdline = (char *) "/opt/x/no-such-program-here";
  cog = load_proc_icon (&other);
  g_assert_true (G_IS_THEMED_ICON (cog));
  g_assert_cmpstr (g_themed_icon_get_names (G_THEMED_ICON (cog))[0], ==, "load-cog-symbolic");
}

/* this system's own /proc: a child the test starts shows, with its command line, and goes when it ends */
static void
test_live (void)
{
  g_autoptr(LoadProcs) procs = NULL;
  g_autoptr(GArray) added = g_array_new (FALSE, FALSE, sizeof (int));
  g_autoptr(GArray) removed = g_array_new (FALSE, FALSE, sizeof (int));
  LoadProc *me, *child;
  pid_t pid;
  int status;

  load_root_set (NULL);
  procs = load_procs_new ();
  pid = fork ();
  g_assert_cmpint (pid, >=, 0);
  if (pid == 0)
    {
      execlp ("sleep", "sleep", "30", NULL);
      _exit (127);
    }
  /* (until it has exec'd) */
  for (int i = 0; i < 200; i++)
    {
      load_procs_refresh (procs, NULL, NULL);
      child = load_procs_get (procs, pid);
      if (child && !g_strcmp0 (child->name, "sleep"))
        break;
      g_usleep (10000);
    }
  child = load_procs_get (procs, pid);
  g_assert_nonnull (child);
  g_assert_cmpstr (child->name, ==, "sleep");
  /* (under qemu-user, VIBEOS_TEST_EMULATED: the arm64 package build, a process's command line begins with the
   * emulator's and the program's paths) */
  if (g_getenv ("VIBEOS_TEST_EMULATED") && strcmp (child->cmdline, "sleep 30"))
    g_assert_true (g_str_has_suffix (child->cmdline, " sleep 30"));
  else
    g_assert_cmpstr (child->cmdline, ==, "sleep 30");
  g_assert_cmpuint (child->uid, ==, getuid ());
  me = load_procs_get (procs, getpid ());
  g_assert_nonnull (me);
  g_assert_cmpint (me->ppid, ==, getppid ());
  g_assert_cmpint (me->state, ==, 'R');
  g_assert_cmpuint (me->resident, >, 0);
  /* paused, then gone */
  g_assert_cmpint (kill (pid, SIGSTOP), ==, 0);
  for (int i = 0; i < 200 && load_procs_get (procs, pid)->state != 'T'; i++)
    {
      g_usleep (10000);
      load_procs_refresh (procs, NULL, NULL);
    }
  g_assert_cmpint (load_procs_get (procs, pid)->state, ==, 'T');
  g_assert_cmpint (kill (pid, SIGKILL), ==, 0);
  g_assert_cmpint (waitpid (pid, &status, 0), ==, pid);
  load_procs_refresh (procs, added, removed);
  g_assert_null (load_procs_get (procs, pid));
  {
    gboolean found = FALSE;

    for (guint i = 0; i < removed->len; i++)
      found |= g_array_index (removed, int, i) == pid;
    g_assert_true (found);
  }
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/load-procs/parse", test_parse);
  g_test_add_func ("/load-procs/fixture", test_fixture);
  g_test_add_func ("/load-procs/sort", test_sort);
  g_test_add_func ("/load-procs/match", test_match);
  g_test_add_func ("/load-procs/icons", test_icons);
  g_test_add_func ("/load-procs/live", test_live);
  return g_test_run ();
}
