/* A process's icon (load-icons.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-icons.h"

#include <gio/gdesktopappinfo.h>
#include <string.h>

static GHashTable *apps;        /* program key -> GAppInfo */

static gboolean
interpreter (const char *base)
{
  static const char *const names[] = { "python", "python3", "perl", "ruby", "gjs", "node", "nodejs", "sh", "bash",
                                       "env", "mono", "java", NULL };

  for (int i = 0; names[i]; i++)
    if (!strcmp (base, names[i]))
      return TRUE;
  return g_str_has_prefix (base, "python3.");
}

char *
load_program_key (const char *argv0, const char *argv1)
{
  g_autofree char *base = argv0 && *argv0 ? g_path_get_basename (argv0) : NULL;

  if (!base)
    return NULL;
  if (interpreter (base) && argv1 && *argv1 && *argv1 != '-')
    {
      g_free (base);
      base = g_path_get_basename (argv1);
    }
  return g_ascii_strdown (base, -1);
}

static void
read_apps (void)
{
  GList *all;

  if (apps)
    return;
  apps = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_object_unref);
  all = g_app_info_get_all ();
  for (GList *l = all; l; l = l->next)
    {
      GAppInfo *info = l->data;
      const char *line = g_app_info_get_commandline (info);
      g_auto(GStrv) argv = NULL;
      char *key;
      int start = 0;

      if (!line || !g_shell_parse_argv (line, NULL, &argv, NULL))
        continue;
      /* past "env VAR=value" */
      if (argv[0] && !strcmp (argv[0], "env"))
        for (start = 1; argv[start] && strchr (argv[start], '='); start++)
          ;
      if (!argv[start])
        continue;
      key = load_program_key (argv[start], argv[start + 1]);
      if (key && !g_hash_table_contains (apps, key))
        g_hash_table_insert (apps, key, g_object_ref (info));
      else
        g_free (key);
      /* and the window class, which a launcher script's program often is */
      if (G_IS_DESKTOP_APP_INFO (info))
        {
          const char *wm = g_desktop_app_info_get_startup_wm_class (G_DESKTOP_APP_INFO (info));

          key = wm ? g_ascii_strdown (wm, -1) : NULL;
          if (key && !g_hash_table_contains (apps, key))
            g_hash_table_insert (apps, key, g_object_ref (info));
          else
            g_free (key);
        }
    }
  g_list_free_full (all, g_object_unref);
}

static GAppInfo *
app_of (const LoadProc *proc)
{
  g_auto(GStrv) argv = NULL;
  g_autofree char *key = NULL, *name = NULL;
  GAppInfo *info = NULL;

  if (proc->kernel)
    return NULL;
  read_apps ();
  if (proc->cmdline && *proc->cmdline)
    {
      argv = g_strsplit (proc->cmdline, " ", 3);
      key = load_program_key (argv[0], argv[0] ? argv[1] : NULL);
      if (key)
        info = g_hash_table_lookup (apps, key);
    }
  if (!info && proc->name)
    {
      name = g_ascii_strdown (proc->name, -1);
      info = g_hash_table_lookup (apps, name);
    }
  return info;
}

GIcon *
load_proc_icon (const LoadProc *proc)
{
  GAppInfo *info = app_of (proc);
  GIcon *icon = info ? g_app_info_get_icon (info) : NULL;

  if (icon)
    return g_object_ref (icon);
  return g_themed_icon_new (proc->kernel ? "load-chip-symbolic" : "load-cog-symbolic");
}

char *
load_proc_app_name (const LoadProc *proc)
{
  GAppInfo *info = app_of (proc);

  return info ? g_strdup (g_app_info_get_display_name (info)) : NULL;
}
