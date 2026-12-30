/* Load's actions on processes (load-act.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-act.h"
#include "load-sys.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib/gi18n.h>
#include <signal.h>
#include <string.h>
#include <sys/resource.h>

/* polkit's messages for the shell's prompt (data/org.vibeos.load.policy.in, GNOME System Monitor's words), here for
 * xgettext: polkitd reads them from Load's translations */
static const char *const policy_strings[] G_GNUC_UNUSED = {
  N_("Kill process"),
  N_("Privileges are required to control other users’ processes"),
  N_("Renice process"),
  N_("Privileges are required to change the priority of processes"),
};

typedef struct {
  LoadActDone done;
  gpointer    data;
} Call;

const char *
load_act_helper (void)
{
  const char *helper = g_getenv ("LOAD_HELPER");

  return helper && *helper ? helper : LIBEXECDIR "/vibeos-load-helper";
}

static void
on_helper_done (GObject *source, GAsyncResult *result, gpointer data)
{
  Call *call = data;
  g_autoptr(GError) error = NULL;
  g_autofree char *err_text = NULL;
  gboolean ran = g_subprocess_communicate_utf8_finish (G_SUBPROCESS (source), result, NULL, &err_text, &error);
  int status = ran && g_subprocess_get_if_exited (G_SUBPROCESS (source))
               ? g_subprocess_get_exit_status (G_SUBPROCESS (source)) : -1;

  /* 0 done; pkexec's 126 (the prompt dismissed) and 127 (not authorized); the helper's own errors on stderr */
  if (status == 0)
    call->done (LOAD_ACT_DONE, NULL, call->data);
  else if (status == 126 || status == 127)
    call->done (LOAD_ACT_CANCELLED, NULL, call->data);
  else
    {
      g_autofree char *why = err_text ? g_strstrip (g_strdup (err_text)) : NULL;

      call->done (LOAD_ACT_FAILED, why && *why ? why : (error ? error->message : _("Unknown error")), call->data);
    }
  g_free (call);
}

/* through pkexec, which asks polkit (org.vibeos.load.policy) */
static void
helper (const char *what, int value, int pid, LoadActDone done, gpointer data)
{
  g_autofree char *v = g_strdup_printf ("%d", value), *p = g_strdup_printf ("%d", pid);
  const char *argv[] = { "pkexec", load_act_helper (), what, v, p, NULL };
  g_autoptr(GError) error = NULL;
  g_autoptr(GSubprocess) process = g_subprocess_newv (argv, G_SUBPROCESS_FLAGS_STDOUT_SILENCE
                                                      | G_SUBPROCESS_FLAGS_STDERR_PIPE, &error);
  Call *call;

  if (!process)
    {
      done (LOAD_ACT_FAILED, error->message, data);
      return;
    }
  call = g_new0 (Call, 1);
  call->done = done;
  call->data = data;
  g_subprocess_communicate_utf8_async (process, NULL, NULL, on_helper_done, call);
}

/* the processes of a fixture tree (LOAD_ROOT) are not this system's: their PIDs are another's here */
static gboolean
fixture (LoadActDone done, gpointer data)
{
  if (!strcmp (load_root_get (), "/"))
    return FALSE;
  done (LOAD_ACT_FAILED, "LOAD_ROOT is set: the processes are a fixture's", data);
  return TRUE;
}

void
load_act_signal (int pid, int sig, LoadActDone done, gpointer data)
{
  if (fixture (done, data))
    return;
  if (pid <= 1)
    {
      done (LOAD_ACT_FAILED, g_strerror (EPERM), data);
      return;
    }
  if (kill (pid, sig) == 0)
    {
      done (LOAD_ACT_DONE, NULL, data);
      return;
    }
  if (errno == EPERM)
    helper ("kill", sig, pid, done, data);
  else
    done (LOAD_ACT_FAILED, g_strerror (errno), data);
}

void
load_act_renice (int pid, int nice, LoadActDone done, gpointer data)
{
  if (fixture (done, data))
    return;
  if (pid <= 0)
    {
      done (LOAD_ACT_FAILED, g_strerror (ESRCH), data);
      return;
    }
  if (setpriority (PRIO_PROCESS, (id_t) pid, nice) == 0)
    {
      done (LOAD_ACT_DONE, NULL, data);
      return;
    }
  if (errno == EPERM || errno == EACCES)
    helper ("renice", nice, pid, done, data);
  else
    done (LOAD_ACT_FAILED, g_strerror (errno), data);
}
