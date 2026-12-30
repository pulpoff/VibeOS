/*
 * vibeos-load-helper kill SIGNAL PID | renice NICE PID: Load's actions on a process that is not the user's own, or a
 * priority higher than the user may set: what GNOME System Monitor's gsm-kill and gsm-renice do, run by Load through
 * pkexec. polkit's two actions (org.vibeos.load.policy, by this program's path and its first argument) ask for the
 * screen lock's PIN or pattern on the shell's prompt, once for a while (auth_admin_keep), as GNOME's do.
 *
 *   kill    sends SIGNAL to PID: only End (SIGTERM), Force stop (SIGKILL), Pause (SIGSTOP) and Resume (SIGCONT), the
 *           four Load offers, and never to PID 1 or below
 *   renice  sets PID's nice value to NICE, -20 (the highest priority) to 19
 *
 * Exit status: 0 done; 1 the kernel refused (the reason on standard error); 2 a wrong call (not one of the above);
 * 3 not root. pkexec itself exits 126 or 127 when polkit refuses.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

static int
number (const char *text, long lo, long hi, long *out)
{
  char *end;
  long v;

  errno = 0;
  v = strtol (text, &end, 10);
  if (errno || end == text || *end || v < lo || v > hi)
    return 0;
  *out = v;
  return 1;
}

static int
usage (const char *self)
{
  fprintf (stderr, "usage: %s kill SIGNAL PID | renice NICE PID (run by Load through pkexec)\n", self);
  return 2;
}

int
main (int argc, char **argv)
{
  long value, pid;

  if (argc != 4)
    return usage (argv[0]);
  if (geteuid () != 0)
    {
      fprintf (stderr, "vibeos-load-helper: root only (Load runs it through pkexec)\n");
      return 3;
    }
  if (!number (argv[3], 2, INT_MAX, &pid))
    return usage (argv[0]);
  if (!strcmp (argv[1], "kill"))
    {
      if (!number (argv[2], 1, 64, &value)
          || (value != SIGTERM && value != SIGKILL && value != SIGSTOP && value != SIGCONT))
        return usage (argv[0]);
      if (kill ((pid_t) pid, (int) value) != 0)
        {
          fprintf (stderr, "%s\n", strerror (errno));
          return 1;
        }
      return 0;
    }
  if (!strcmp (argv[1], "renice"))
    {
      if (!number (argv[2], -20, 19, &value))
        return usage (argv[0]);
      if (setpriority (PRIO_PROCESS, (id_t) pid, (int) value) != 0)
        {
          fprintf (stderr, "%s\n", strerror (errno));
          return 1;
        }
      return 0;
    }
  return usage (argv[0]);
}
