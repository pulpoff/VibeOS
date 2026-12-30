/* vibeos-load-helper (src/load-helper.c), what it does and what it refuses: as a user (refused: root only), then as
 * root in a user namespace of the test's own (unshare -r; skipped where that is not allowed), on a child of the
 * test's: Pause, Resume, a lower priority, End. It never sends anything to another process: a wrong call is refused
 * before the PID is used. */
#include <glib.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *helper;

/* the helper's exit status, run as is or (`root`) as root in a user namespace */
static int
run (gboolean root, const char *a, const char *b, const char *c)
{
  const char *argv[] = { "unshare", "-r", helper, a, b, c, NULL };
  const char **args = root ? argv : argv + 2;
  g_autoptr(GError) error = NULL;
  int status = -1;

  if (!g_spawn_sync (NULL, (char **) args, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL
                                                   | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL, &status,
                     &error))
    g_error ("%s", error->message);
  return WIFEXITED (status) ? WEXITSTATUS (status) : -1;
}

static gboolean
namespaces (void)
{
  const char *argv[] = { "unshare", "-r", "true", NULL };
  int status = -1;

  return g_spawn_sync (NULL, (char **) argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL
                                                     | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL, &status,
                       NULL)
         && WIFEXITED (status) && WEXITSTATUS (status) == 0;
}

static void
test_user (void)
{
  if (geteuid () == 0)
    {
      g_test_skip ("run as root");
      return;
    }
  /* (exit 3: root only, whatever it is asked) */
  g_assert_cmpint (run (FALSE, "kill", "15", "999999"), ==, 3);
  g_assert_cmpint (run (FALSE, "renice", "0", "999999"), ==, 3);
}

static void
test_root (void)
{
  char pid_text[16];
  pid_t pid;
  int status;

  if (!namespaces ())
    {
      g_test_skip ("no user namespaces here (unshare -r)");
      return;
    }
  /* wrong calls: exit 2, nothing sent */
  g_assert_cmpint (run (TRUE, "kill", "15", "1"), ==, 2);
  g_assert_cmpint (run (TRUE, "kill", "15", "0"), ==, 2);
  g_assert_cmpint (run (TRUE, "kill", "15", "-1"), ==, 2);
  g_assert_cmpint (run (TRUE, "kill", "1", "999999"), ==, 2);
  g_assert_cmpint (run (TRUE, "kill", "11", "999999"), ==, 2);
  g_assert_cmpint (run (TRUE, "kill", "x", "999999"), ==, 2);
  g_assert_cmpint (run (TRUE, "kill", "15", "12x"), ==, 2);
  g_assert_cmpint (run (TRUE, "renice", "20", "999999"), ==, 2);
  g_assert_cmpint (run (TRUE, "renice", "-21", "999999"), ==, 2);
  g_assert_cmpint (run (TRUE, "frob", "15", "999999"), ==, 2);
  g_assert_cmpint (run (TRUE, "kill", "15", NULL), ==, 2);
  /* a process that is not there: the kernel says no */
  g_assert_cmpint (run (TRUE, "kill", "15", "2147483646"), ==, 1);

  /* the test's own child: paused, resumed, a lower priority, ended */
  pid = fork ();
  g_assert_cmpint (pid, >=, 0);
  if (pid == 0)
    {
      execlp ("sleep", "sleep", "30", NULL);
      _exit (127);
    }
  g_snprintf (pid_text, sizeof pid_text, "%d", pid);
  g_assert_cmpint (run (TRUE, "kill", "19", pid_text), ==, 0);
  g_assert_cmpint (waitpid (pid, &status, WUNTRACED), ==, pid);
  g_assert_true (WIFSTOPPED (status));
  g_assert_cmpint (run (TRUE, "kill", "18", pid_text), ==, 0);
  g_assert_cmpint (waitpid (pid, &status, WCONTINUED), ==, pid);
  g_assert_true (WIFCONTINUED (status));
  /* (a lower priority than the one it has: the test may run under nice itself, and a higher one is root's own) */
  {
    int nice = MIN (getpriority (PRIO_PROCESS, (id_t) pid) + 1, 19);
    char nice_text[8];

    g_snprintf (nice_text, sizeof nice_text, "%d", nice);
    g_assert_cmpint (run (TRUE, "renice", nice_text, pid_text), ==, 0);
    g_assert_cmpint (getpriority (PRIO_PROCESS, (id_t) pid), ==, nice);
  }
  g_assert_cmpint (run (TRUE, "kill", "15", pid_text), ==, 0);
  g_assert_cmpint (waitpid (pid, &status, 0), ==, pid);
  g_assert_true (WIFSIGNALED (status));
  g_assert_cmpint (WTERMSIG (status), ==, SIGTERM);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_assert_cmpint (argc, ==, 2);
  helper = argv[1];
  g_test_add_func ("/load-helper/user", test_user);
  g_test_add_func ("/load-helper/root", test_root);
  return g_test_run ();
}
