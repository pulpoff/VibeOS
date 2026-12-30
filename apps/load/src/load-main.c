/* vibeos-load: Load, GNOME System Monitor for VibeOS's phones: how busy the device is, live (the CPU's cores, memory
 * and swap, the network, the disks), its processes (to end, pause or reprioritise one) and its file systems, each on
 * a tab (load-window.h).
 *
 * LOAD_ROOT in the environment reads /proc, /sys and /etc/passwd under another directory (the tests' fixtures, for
 * pictures of a phone's numbers taken on a computer).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-sys.h"
#include "load-window.h"

#include <glib/gi18n.h>
#include <locale.h>
#include <vibeos.h>

#define LOAD_APP_ID "vibeos.Load"

static void
on_quit (GSimpleAction *action, GVariant *parameter, gpointer app)
{
  g_application_quit (app);
}

static void
on_startup (GApplication *app, gpointer data)
{
  static const GActionEntry actions[] = { { "quit", on_quit, NULL, NULL, NULL } };
  static const char *const quit_accels[] = { "<Control>q", NULL };

  g_action_map_add_action_entries (G_ACTION_MAP (app), actions, G_N_ELEMENTS (actions), app);
  gtk_application_set_accels_for_action (GTK_APPLICATION (app), "app.quit", quit_accels);
  /* the text follows Font size and Bold text; the stylesheet in sp and dp, over libvibeos's */
  vibeos_init_full (VIBEOS_INIT_SCALED_TEXT);
  vibeos_css_load_resource ("/vibeos/Load/load.css", GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
}

static void
on_activate (GApplication *app, gpointer data)
{
  GtkWindow *window = gtk_application_get_active_window (GTK_APPLICATION (app));

  if (!window)
    window = GTK_WINDOW (load_window_new (GTK_APPLICATION (app)));
  gtk_window_present (window);
}

int
main (int argc, char **argv)
{
  g_autoptr(GtkApplication) app = NULL;

  setlocale (LC_ALL, "");
  bindtextdomain (GETTEXT_PACKAGE, LOCALEDIR);
  bind_textdomain_codeset (GETTEXT_PACKAGE, "UTF-8");
  textdomain (GETTEXT_PACKAGE);
  load_root_set (g_getenv ("LOAD_ROOT"));
  /* (a name: "Load" in every language) */
  g_set_application_name ("Load");
  app = gtk_application_new (LOAD_APP_ID, G_APPLICATION_DEFAULT_FLAGS);
  g_signal_connect (app, "startup", G_CALLBACK (on_startup), NULL);
  g_signal_connect (app, "activate", G_CALLBACK (on_activate), NULL);
  return g_application_run (G_APPLICATION (app), argc, argv);
}
