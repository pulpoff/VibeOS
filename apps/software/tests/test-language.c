/* Software in a new language while it runs. Settings changes the session's language at once and tells the programs
 * that run by vibeos.Locale.Changed (libvibeos's vibeos-locale.h); Software's window stayed in the language Software
 * had started in until it was closed and opened again (the owner, 12-30: German to English, "in software everything
 * is still in german"). Here a window made in German, on a session bus of the test's own, hears English as Settings
 * sends it: its tabs are named in English then, on the tab that showed, with the app page that was open made again
 * over it. Text typed into a page keeps the window as it is until that page has gone, and then it follows the next
 * language (German again).
 *
 * Needs a display (GDK_BACKEND=broadway with gtk4-broadwayd will do), dbus-daemon and the de_DE.UTF-8 locale; without
 * one of them it is skipped (77). The store is one that cannot be reached: the pages say so, in their language. */
#include "sw-pages.h"
#include "sw-window.h"

#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <locale.h>
#include <stdio.h>
#include <string.h>
#include <vibeos.h>

#ifndef SW_TEST_LOCALEDIR
#error SW_TEST_LOCALEDIR: the build's po directory, with each language's LC_MESSAGES/vibeos-software.mo
#endif

static int bad;

#define CHECK(cond, ...) do { if (!(cond)) { bad++; printf ("FAILED: " __VA_ARGS__); printf ("\n"); } } while (0)

static GDBusConnection *settings_bus;   /* Settings' own connection, which sends the change */

/* a label of @widget's (any of them, shown or not) reads @text */
static gboolean
has_label (GtkWidget *widget, const char *text)
{
  if (GTK_IS_LABEL (widget) && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (widget)), text))
    return TRUE;
  for (GtkWidget *child = gtk_widget_get_first_child (widget); child; child = gtk_widget_get_next_sibling (child))
    if (has_label (child, text))
      return TRUE;
  return FALSE;
}

static GtkWidget *
find_type (GtkWidget *widget, GType type)
{
  if (G_TYPE_CHECK_INSTANCE_TYPE (widget, type))
    return widget;
  for (GtkWidget *child = gtk_widget_get_first_child (widget); child; child = gtk_widget_get_next_sibling (child))
    {
      GtkWidget *found = find_type (child, type);

      if (found)
        return found;
    }
  return NULL;
}

static gboolean
on_settled (gpointer data)
{
  *(gboolean *) data = TRUE;
  return G_SOURCE_REMOVE;
}

/* the main loop for @ms */
static void
settle (guint ms)
{
  gboolean done = FALSE;

  g_timeout_add (ms, on_settled, &done);
  while (!done)
    g_main_context_iteration (NULL, TRUE);
}

/* the main loop until a label of @window reads @text, for at most 5 s */
static gboolean
wait_for_label (GtkWidget *window, const char *text)
{
  gint64 end = g_get_monotonic_time () + 5 * G_USEC_PER_SEC;

  while (!has_label (window, text) && g_get_monotonic_time () < end)
    settle (20);
  return has_label (window, text);
}

/* the session's language as Settings sets it (vibeos_locale_set_session's signal) */
static void
tell (const char *language)
{
  g_auto (GStrv) env = vibeos_locale_session_environment (language, NULL);
  g_autoptr (GError) error = NULL;

  if (!g_dbus_connection_emit_signal (settings_bus, NULL, "/vibeos/Locale", "vibeos.Locale", "Changed",
                                      g_variant_new ("(^as)", env), &error)
      || !g_dbus_connection_flush_sync (settings_bus, NULL, &error))
    g_error ("the change could not be sent: %s", error->message);
}

static int
selected_tab (GtkWidget *window)
{
  GtkWidget *nav = find_type (window, VIBEOS_TYPE_NAV_BAR);

  return nav ? vibeos_nav_bar_get_selected (VIBEOS_NAV_BAR (nav)) : -1;
}

static void
run (GApplication *app, gpointer data)
{
  GtkWidget *window = sw_window_new (GTK_APPLICATION (app)), *field;
  g_autoptr (JsonObject) summary = json_object_new ();
  GtkWidget *page;

  sw_window_follow_language (GTK_APPLICATION (app));
  gtk_window_present (GTK_WINDOW (window));
  settle (300);

  /* German, as Software started */
  CHECK (has_label (window, "Highlights") && has_label (window, "Spiele") && !has_label (window, "Featured"),
         "the window is not in German at its start");

  /* on Games, with an app's page open */
  sw_window_show_tab (window, SW_TAB_GAMES);
  json_object_set_string_member (summary, "id", "test.Example");
  json_object_set_string_member (summary, "name", "Example Game");
  sw_window_open_app (window, "test.Example", summary);
  settle (600);

  /* English from Settings: the window follows at once */
  tell ("C.UTF-8");
  CHECK (wait_for_label (window, "Featured"), "the window did not follow English: no \"Featured\"");
  CHECK (has_label (window, "Games") && has_label (window, "Mine"), "the tabs are not all in English");
  CHECK (!has_label (window, "Highlights") && !has_label (window, "Spiele") && !has_label (window, "Meine Apps"),
         "German is left in the window");
  CHECK (!sw_window_language_pending (window), "the change still waits, with nothing typed");
  CHECK (selected_tab (window) == SW_TAB_GAMES, "the tab is %d, not Games, after the change", selected_tab (window));
  CHECK (has_label (window, "Example Game"), "the app's page was not made again");
  settle (300);

  /* text typed into a page holds the window as it is: here an address on the sign-in page */
  sw_window_push (window, sw_sign_in_page_new ());
  settle (600);
  page = vibeos_page_stack_get_top (VIBEOS_PAGE_STACK (find_type (window, VIBEOS_TYPE_PAGE_STACK)));
  field = page ? find_type (page, GTK_TYPE_TEXT) : NULL;
  CHECK (field != NULL, "the sign-in page has no field");
  if (field)
    gtk_editable_set_text (GTK_EDITABLE (field), "someone@example.org");
  tell ("de_DE.UTF-8");
  settle (1000);
  CHECK (has_label (window, "Featured") && !has_label (window, "Highlights"),
         "the window changed with text typed into a page");
  CHECK (sw_window_language_pending (window), "the change does not wait for the typed text");
  if (field)
    CHECK (!g_strcmp0 (gtk_editable_get_text (GTK_EDITABLE (field)), "someone@example.org"),
           "the typed text is gone");

  /* the page gone, the window follows */
  sw_window_pop_to_tabs (window);
  CHECK (wait_for_label (window, "Highlights"), "the window did not follow once the typed text had gone");
  CHECK (!has_label (window, "Featured") && !sw_window_language_pending (window),
         "the window is not wholly in German after the page went");
  CHECK (selected_tab (window) == SW_TAB_GAMES, "the tab is %d, not Games, after the second change",
         selected_tab (window));

  gtk_window_destroy (GTK_WINDOW (window));
  g_application_quit (app);
}

/* the test's own directory, and what is in it */
static void
remove_tree (const char *path)
{
  g_autoptr (GDir) dir = g_dir_open (path, 0, NULL);
  const char *name;

  while (dir && (name = g_dir_read_name (dir)))
    {
      g_autofree char *child = g_build_filename (path, name, NULL);

      if (g_file_test (child, G_FILE_TEST_IS_DIR) && !g_file_test (child, G_FILE_TEST_IS_SYMLINK))
        remove_tree (child);
      else
        g_unlink (child);
    }
  g_rmdir (path);
}

int
main (int argc, char **argv)
{
  static const char *const unset[] = { "LANGUAGE", "LC_ALL", "LC_MESSAGES", "LC_TIME", "LC_NUMERIC", "LC_MONETARY",
                                       "LC_MEASUREMENT", "LC_PAPER", NULL };
  g_autofree char *home = g_dir_make_tmp ("sw-language-XXXXXX", NULL);
  g_autofree char *daemon = g_find_program_in_path ("dbus-daemon");
  GTestDBus *bus;
  GDBusConnection *session;
  g_autoptr (GtkApplication) app = NULL;
  g_autoptr (GError) error = NULL;
  g_autofree char *display = NULL, *runtime = NULL;
  const char *messages;

  /* the user's own folders untouched: the store's kept answers, the account's token */
  g_assert (home);
  g_setenv ("HOME", home, TRUE);
  for (guint i = 0; i < 4; i++)
    {
      static const char *const names[] = { "XDG_CACHE_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME" };
      g_autofree char *dir = g_build_filename (home, names[i], NULL);

      g_setenv (names[i], dir, TRUE);
    }
  {
    g_autofree char *token = g_build_filename (home, "token", NULL);

    g_setenv ("VIBEOS_SOFTWARE_TOKEN_FILE", token, TRUE);
  }

  /* German, as the session started in it */
  g_setenv ("LANG", "de_DE.UTF-8", TRUE);
  for (guint i = 0; unset[i]; i++)
    g_unsetenv (unset[i]);
  messages = setlocale (LC_ALL, "") ? setlocale (LC_MESSAGES, NULL) : NULL;
  if (!messages || !g_str_has_prefix (messages, "de_DE"))
    {
      printf ("skipped: no de_DE.UTF-8 locale\n");
      remove_tree (home);
      return 77;
    }
  bindtextdomain (GETTEXT_PACKAGE, SW_TEST_LOCALEDIR);
  bind_textdomain_codeset (GETTEXT_PACKAGE, "UTF-8");
  textdomain (GETTEXT_PACKAGE);
  if (!strcmp (_("Featured"), "Featured"))
    {
      printf ("FAILED: no German translation in " SW_TEST_LOCALEDIR "\n");
      remove_tree (home);
      return 1;
    }

  /* a bus of the test's own before anything connects to one (GTK asks the portal on it) */
  if (!daemon)
    {
      printf ("skipped: no dbus-daemon\n");
      remove_tree (home);
      return 77;
    }
  /* (GTestDBus unsets the display's variables, which the display still needs) */
  display = g_strdup (g_getenv ("DISPLAY"));
  runtime = g_strdup (g_getenv ("XDG_RUNTIME_DIR"));
  bus = g_test_dbus_new (G_TEST_DBUS_NONE);
  g_test_dbus_up (bus);
  if (display)
    g_setenv ("DISPLAY", display, TRUE);
  if (runtime)
    g_setenv ("XDG_RUNTIME_DIR", runtime, TRUE);
  if (!gtk_init_check ())
    {
      printf ("skipped: no display\n");
      g_test_dbus_down (bus);
      g_object_unref (bus);
      remove_tree (home);
      return 77;
    }
  settings_bus = g_dbus_connection_new_for_address_sync (g_test_dbus_get_bus_address (bus),
                                                         G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT
                                                         | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
                                                         NULL, NULL, &error);
  if (!settings_bus)
    g_error ("no second connection to the test's bus: %s", error->message);

  app = gtk_application_new ("vibeos.Software.TestLanguage", G_APPLICATION_NON_UNIQUE);
  g_signal_connect (app, "activate", G_CALLBACK (run), NULL);
  g_application_run (G_APPLICATION (app), 0, NULL);

  g_clear_object (&settings_bus);
  g_clear_object (&app);
  /* libvibeos keeps its connection to the bus for the language as long as the program runs: the bus stopped under
   * it, and the test bus left as it is (g_test_dbus_down, and its unref, would wait 30 s for the connection to go) */
  session = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
  if (session)
    g_dbus_connection_set_exit_on_close (session, FALSE);
  g_clear_object (&session);
  g_test_dbus_stop (bus);
  remove_tree (home);
  printf ("%s\n", bad ? "FAILED" : "ok");
  return bad ? 1 : 0;
}
