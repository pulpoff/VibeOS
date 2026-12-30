/* load-act: what the details sheet does to a process: a signal (End, Force stop, Pause, Resume) or a new priority.
 *
 * As GNOME System Monitor does it (procactions.cpp): kill(2) or setpriority(2) at once when the process is the user's
 * own (and the priority goes no higher); else, as for another user's process or a higher priority, through polkit:
 * pkexec runs Load's helper (vibeos-load-helper), and the shell asks for the screen lock's PIN or pattern. */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef enum {
  LOAD_ACT_DONE,
  LOAD_ACT_CANCELLED,           /* the prompt was dismissed, or polkit said no */
  LOAD_ACT_FAILED,              /* the reason is in `message` */
} LoadActResult;

typedef void (*LoadActDone) (LoadActResult result, const char *message, gpointer data);

void load_act_signal (int pid, int signal, LoadActDone done, gpointer data);
void load_act_renice (int pid, int nice, LoadActDone done, gpointer data);

/* the helper's path: LIBEXECDIR's, or LOAD_HELPER in the environment (the tests') */
const char *load_act_helper (void);

G_END_DECLS
