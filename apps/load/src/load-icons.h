/* load-icons: a process's icon, as GNOME System Monitor's process list shows one (prettytable.cpp): its app's, found by
 * the program the app's desktop file runs, else a cog (or a chip for a kernel thread). */
#pragma once

#include <gio/gio.h>

#include "load-procs.h"

G_BEGIN_DECLS

/* (a reference of its own; the apps are read the first time) */
GIcon *load_proc_icon     (const LoadProc *proc);
/* the app's name, for a process of an app ("Clock" for vibeos-clock), or NULL */
char  *load_proc_app_name (const LoadProc *proc);

/* the key a program is found by: its file's name, lower-cased, without an interpreter's ("python3 foo.py" is foo.py) */
char  *load_program_key   (const char *argv0, const char *argv1);

G_END_DECLS
