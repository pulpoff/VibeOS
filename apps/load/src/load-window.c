/* Load's window (load-window.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-window.h"
#include "load-format.h"
#include "load-fs-page.h"
#include "load-prefs.h"
#include "load-proc-page.h"
#include "load-proc-sheet.h"
#include "load-procs.h"
#include "load-resources.h"
#include "load-sys.h"

#include <glib/gi18n.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <vibeos.h>

#define GRAPH_MS     1000       /* GNOME's graph-update-interval */
#define FS_MS        5000       /* its disks-interval */
#define TWO_COLUMNS  840        /* dp: the cards two by two from this width */
#define WIDE_LIST    600        /* the extra columns as columns */

enum { TAB_RESOURCES, TAB_PROCESSES, TAB_FS, N_TABS };

typedef struct {
  GtkWidget    *window, *bar, *search, *more, *nav, *rail, *tabs, *stack, *snackbar;
  GtkWidget    *pages[N_TABS], *sheet, *settings;
  VibeosLayout *layout;
  LoadSampler  *sampler;
  LoadProcs    *procs;
  LoadPrefs     prefs;
  char         *prefs_path;
  int           current;
  guint         graph_timer, proc_timer, fs_timer, proc_interval, soon;
  gint64        hidden_at;      /* monotonic µs the window went out of sight, 0 while it shows */
  gboolean      shown, procs_read;
} Win;

static const VibeosAboutSection about_credits[] = {
  /* TRANSLATORS: the app it is modelled on */
  { N_("GNOME System Monitor"), N_("Load is modelled on <a href=\"https://apps.gnome.org/SystemMonitor/\">GNOME System "
                                   "Monitor</a>: its tabs, its graphs, its columns and its words.") },
  /* TRANSLATORS: keep the links' markup as it is */
  { "Font Awesome", N_("The icons are <a href=\"https://fontawesome.com\">Font Awesome</a> Free's, under the Creative "
                       "Commons Attribution 4.0 License.") },
  { NULL }
};

static const VibeosAboutSection about_legal[] = {
  { N_("GNOME System Monitor"), N_("GNOME System Monitor is under the GNU General Public License, version 2 or "
                                   "later; Load uses its translations of the words they share.") },
  /* TRANSLATORS: keep the links' markup as it is */
  { "Font Awesome", N_("Font Awesome Free 7.0.0 by Fonticons, Inc., icons under "
                       "<a href=\"https://creativecommons.org/licenses/by/4.0/\">CC BY 4.0</a>.") },
  { NULL }
};

/* (the app's name is a name: "Load" in every language) */
static const VibeosAboutInfo about = { .name = "Load", .icon_name = "vibeos.Load", .credits = about_credits,
                                       .legal = about_legal };

static const char *
tab_title (int tab)
{
  switch (tab)
    {
    case TAB_RESOURCES:
      return _("Resources");
    case TAB_PROCESSES:
      return _("Processes");
    default:
      return _("File Systems");
    }
}

static const char *
tab_icon (int tab)
{
  switch (tab)
    {
    case TAB_RESOURCES:
      return "load-chart-symbolic";
    case TAB_PROCESSES:
      return "load-list-symbolic";
    default:
      return "load-hard-drive-symbolic";
    }
}

static void update_activity (Win *win);

static void
save_prefs (Win *win)
{
  g_autoptr(GError) error = NULL;

  if (!load_prefs_save (&win->prefs, win->prefs_path, &error))
    g_warning ("%s", error->message);
}

static void
toast (Win *win, const char *text)
{
  vibeos_snackbar_show (VIBEOS_SNACKBAR (win->snackbar), text, NULL, NULL, NULL, VIBEOS_SNACKBAR_LONG);
}

static gboolean
visible (Win *win)
{
  return gtk_widget_get_mapped (win->window) && !gtk_window_is_suspended (GTK_WINDOW (win->window));
}

/* ---- sampling ------------------------------------------------------------------------------------------------- */

static void
sample_graphs (Win *win)
{
  LoadSample sample;

  load_sampler_sample (win->sampler, g_get_monotonic_time (), &sample);
  load_resources_push (win->pages[TAB_RESOURCES], &sample);
}

static gboolean
on_graph_tick (gpointer data)
{
  sample_graphs (data);
  return G_SOURCE_CONTINUE;
}

static void
read_procs (Win *win)
{
  load_procs_set_divide (win->procs, win->prefs.divide);
  load_procs_refresh (win->procs, NULL, NULL);
  win->procs_read = TRUE;
  load_proc_page_update (win->pages[TAB_PROCESSES]);
  if (win->sheet)
    load_proc_sheet_update (win->sheet);
}

static gboolean
on_proc_tick (gpointer data)
{
  read_procs (data);
  return G_SOURCE_CONTINUE;
}

static void
read_fs (Win *win)
{
  load_fs_page_update (win->pages[TAB_FS], win->prefs.show_all_fs);
}

static gboolean
on_fs_tick (gpointer data)
{
  read_fs (data);
  return G_SOURCE_CONTINUE;
}

/* the timers for what shows: the graphs while the window shows (whichever tab, so they are whole when their tab comes
 * back), the list while its tab or a process's details show, the file systems while theirs show */
static void
update_activity (Win *win)
{
  gboolean shown = visible (win);
  gboolean procs = shown && (win->current == TAB_PROCESSES || win->sheet);
  gboolean fs = shown && win->current == TAB_FS;
  guint interval = (guint) win->prefs.interval * 1000;

  if (shown && !win->shown)
    {
      /* back in sight: the time it was hidden as a gap in the graphs, the average over it not shown */
      if (win->hidden_at)
        {
          int seconds = (int) ((g_get_monotonic_time () - win->hidden_at) / G_USEC_PER_SEC);

          load_resources_gap (win->pages[TAB_RESOURCES], MIN (seconds, 60));
          load_sampler_reset (win->sampler);
        }
      win->hidden_at = 0;
      sample_graphs (win);
      win->graph_timer = g_timeout_add (GRAPH_MS, on_graph_tick, win);
    }
  else if (!shown && win->shown)
    {
      win->hidden_at = g_get_monotonic_time ();
      g_clear_handle_id (&win->graph_timer, g_source_remove);
    }
  win->shown = shown;

  if (procs && (!win->proc_timer || win->proc_interval != interval))
    {
      g_clear_handle_id (&win->proc_timer, g_source_remove);
      read_procs (win);
      win->proc_interval = interval;
      win->proc_timer = g_timeout_add (interval, on_proc_tick, win);
    }
  else if (!procs)
    g_clear_handle_id (&win->proc_timer, g_source_remove);

  if (fs && !win->fs_timer)
    {
      read_fs (win);
      win->fs_timer = g_timeout_add (FS_MS, on_fs_tick, win);
    }
  else if (!fs)
    g_clear_handle_id (&win->fs_timer, g_source_remove);
}

static gboolean
on_soon (gpointer data)
{
  Win *win = data;

  win->soon = 0;
  if (win->proc_timer)
    read_procs (win);
  return G_SOURCE_REMOVE;
}

/* after an action: the list a moment later, the process ended or paused by then */
static void
read_soon (Win *win)
{
  g_clear_handle_id (&win->soon, g_source_remove);
  win->soon = g_timeout_add (250, on_soon, win);
}

/* ---- the tabs ------------------------------------------------------------------------------------------------- */

static void
set_tab (Win *win, int tab)
{
  tab = CLAMP (tab, 0, N_TABS - 1);
  win->current = tab;
  gtk_stack_set_visible_child (GTK_STACK (win->tabs), win->pages[tab]);
  vibeos_top_bar_set_title (VIBEOS_TOP_BAR (win->bar), tab_title (tab));
  vibeos_nav_bar_set_selected (VIBEOS_NAV_BAR (win->nav), tab);
  vibeos_nav_rail_set_selected (VIBEOS_NAV_RAIL (win->rail), tab);
  gtk_widget_set_visible (win->search, tab == TAB_PROCESSES);
  if (win->prefs.tab != tab)
    {
      win->prefs.tab = tab;
      save_prefs (win);
    }
  update_activity (win);
}

static void
on_tab_selected (GtkWidget *widget, int index, Win *win)
{
  set_tab (win, index);
}

/* ---- the process list and its details ------------------------------------------------------------------------- */

static void
on_sheet_acted (gpointer data)
{
  read_soon (data);
}

static void
on_sheet_message (const char *text, gpointer data)
{
  toast (data, text);
}

static void
on_sheet_closed (gpointer data)
{
  Win *win = data;

  g_clear_object (&win->sheet);
  update_activity (win);
}

static void
open_sheet (Win *win, int pid, GtkWidget *row)
{
  const LoadProcSheetHost host = { on_sheet_acted, on_sheet_message, on_sheet_closed, win };
  GtkWidget *sheet;

  if (win->sheet)
    return;
  if (!win->procs_read)
    read_procs (win);
  sheet = load_proc_sheet_open (row ? row : win->window, win->procs, pid, &host);
  if (!sheet)
    return;
  win->sheet = g_object_ref (sheet);
  update_activity (win);
}

static void
on_proc_open (int pid, GtkWidget *row, gpointer data)
{
  open_sheet (data, pid, row);
}

static void
on_proc_changed (gpointer data)
{
  save_prefs (data);
}

static void
on_search (GtkWidget *button, Win *win)
{
  GtkWidget *page = win->pages[TAB_PROCESSES];

  load_proc_page_set_search (page, !load_proc_page_get_search (page));
}

static void
on_fs_message (const char *text, gpointer data)
{
  toast (data, text);
}

/* ---- Settings ------------------------------------------------------------------------------------------------- */

static void
on_settings_back (VibeosTopBar *bar, Win *win)
{
  vibeos_page_stack_pop (VIBEOS_PAGE_STACK (win->stack));
}

static void
prefs_changed (Win *win)
{
  save_prefs (win);
  load_proc_page_prefs_changed (win->pages[TAB_PROCESSES]);
  if (win->current == TAB_FS && visible (win))
    read_fs (win);
  if (win->proc_timer)
    read_procs (win);
  update_activity (win);
}

static void
on_switch (GObject *sw, GParamSpec *pspec, Win *win)
{
  gboolean *field = g_object_get_data (sw, "load-field");
  gboolean on = vibeos_switch_get_active (VIBEOS_SWITCH (sw));

  if (*field == on)
    return;
  *field = on;
  prefs_changed (win);
}

static void
switch_row (Win *win, GtkWidget *group, const char *title, const char *summary, gboolean *field)
{
  GtkWidget *row = vibeos_settings_row_switch (group, NULL, title, summary, NULL, NULL);
  GtkWidget *sw = vibeos_settings_row_get_switch (row);

  vibeos_switch_set_active (VIBEOS_SWITCH (sw), *field);
  g_object_set_data (G_OBJECT (sw), "load-field", field);
  g_signal_connect (sw, "notify::active", G_CALLBACK (on_switch), win);
}

static char *
interval_text (int seconds)
{
  /* TRANSLATORS: how often the process list is read again */
  if (seconds == 1)
    return g_strdup (_("Every second"));
  /* TRANSLATORS: how often the process list is read again, every 2, 3 or 5 seconds */
  return g_strdup_printf (ngettext ("Every %d second", "Every %d seconds", seconds), seconds);
}

static void
on_interval_picked (GtkWidget *picker, guint index, gpointer data)
{
  Win *win = data;
  GtkWidget *row = g_object_get_data (G_OBJECT (win->settings), "load-interval-row");
  g_autofree char *text = NULL;

  win->prefs.interval = load_prefs_interval_at (index);
  text = interval_text (win->prefs.interval);
  vibeos_list_row_set_summary (VIBEOS_LIST_ROW (row), text);
  prefs_changed (win);
}

static void
on_interval_row (GtkWidget *row, Win *win)
{
  char *texts[LOAD_N_INTERVALS] = { NULL };
  const char *labels[LOAD_N_INTERVALS + 1] = { NULL };
  guint selected = 2;
  GtkWidget *picker;

  for (int i = 0; i < LOAD_N_INTERVALS; i++)
    {
      texts[i] = interval_text (load_prefs_interval_at (i));
      labels[i] = texts[i];
      if (load_prefs_interval_at (i) == win->prefs.interval)
        selected = i;
    }
  picker = vibeos_settings_picker_new (_("Update interval"), labels, selected, on_interval_picked, win);
  g_signal_connect (vibeos_settings_page_get_bar (picker), "back", G_CALLBACK (on_settings_back), win);
  for (int i = 0; i < LOAD_N_INTERVALS; i++)
    g_free (texts[i]);
  vibeos_page_stack_push (VIBEOS_PAGE_STACK (win->stack), picker);
}

static void
on_settings_destroy (GtkWidget *page, Win *win)
{
  if (win->settings == page)
    win->settings = NULL;
}

static GtkWidget *
settings_page (Win *win)
{
  GtkWidget *content, *page = vibeos_settings_page_new (_("Settings"), &content), *group, *row;
  g_autofree char *interval = interval_text (win->prefs.interval);

  win->settings = page;
  g_signal_connect (page, "destroy", G_CALLBACK (on_settings_destroy), win);
  group = vibeos_settings_group (content, _("Processes"));
  /* (GNOME's "Update interval in seconds") */
  row = vibeos_list_row_new (_("Update interval"), interval);
  vibeos_list_row_set_activatable (VIBEOS_LIST_ROW (row), TRUE);
  vibeos_list_row_set_chevron (VIBEOS_LIST_ROW (row));
  g_signal_connect (row, "clicked", G_CALLBACK (on_interval_row), win);
  g_object_set_data (G_OBJECT (page), "load-interval-row", row);
  vibeos_card_list_append (VIBEOS_CARD_LIST (group), row);
  /* (GNOME's "Divide CPU usage by CPU count", its Solaris mode) */
  switch_row (win, group, _("Divide CPU usage by CPU count"),
              _("A process busy on one core of eight shows 12.5%, not 100%"), &win->prefs.divide);
  /* TRANSLATORS: the process list's columns beyond name, CPU, memory and PID; on a phone, a line under the name */
  group = vibeos_settings_group (content, _("Columns"));
  switch_row (win, group, _("User"), NULL, &win->prefs.col_user);
  switch_row (win, group, _("Status"), NULL, &win->prefs.col_status);
  switch_row (win, group, _("CPU Time"), NULL, &win->prefs.col_cpu_time);
  switch_row (win, group, _("Priority"), NULL, &win->prefs.col_priority);
  group = vibeos_settings_group (content, _("File Systems"));
  /* (GNOME's "Show _all file systems") */
  switch_row (win, group, _("Show all file systems"), _("The system's own too, such as those in memory"),
              &win->prefs.show_all_fs);
  vibeos_settings_footnote (content, _("Load reads what it shows from the system itself; nothing leaves the device."));
  g_signal_connect (vibeos_settings_page_get_bar (page), "back", G_CALLBACK (on_settings_back), win);
  return page;
}

static void
open_settings (gpointer data)
{
  Win *win = data;

  if (vibeos_page_stack_get_depth (VIBEOS_PAGE_STACK (win->stack)) > 1)
    return;
  vibeos_page_stack_push (VIBEOS_PAGE_STACK (win->stack), settings_page (win));
}

static void
on_more (GtkWidget *button, Win *win)
{
  VibeosMenu *menu = vibeos_menu_new ();

  vibeos_menu_append (menu, _("Settings"), open_settings, win);
  vibeos_menu_append_about (menu, &about);
  vibeos_menu_present (menu, button);
}

/* ---- layout, back, shown -------------------------------------------------------------------------------------- */

static void
update_layout (Win *win)
{
  int width = vibeos_layout_get_width (win->layout);
  /* a rail at the side on a tablet and in landscape, where the height is short; the bottom bar on a phone upright */
  gboolean rail = vibeos_layout_is_tablet (win->layout) || vibeos_layout_is_landscape (win->layout);
  int content = width - (rail ? 80 : 0);

  gtk_widget_set_visible (win->rail, rail);
  gtk_widget_set_visible (win->nav, !rail);
  load_resources_set_columns (win->pages[TAB_RESOURCES], content >= TWO_COLUMNS ? 2 : 1);
  load_fs_page_set_columns (win->pages[TAB_FS], content >= TWO_COLUMNS ? 2 : 1);
  load_proc_page_set_wide (win->pages[TAB_PROCESSES], content >= WIDE_LIST);
}

static gboolean
on_back_key (GtkWidget *widget, GVariant *args, gpointer data)
{
  Win *win = data;

  if (vibeos_page_stack_get_depth (VIBEOS_PAGE_STACK (win->stack)) > 1)
    vibeos_page_stack_pop (VIBEOS_PAGE_STACK (win->stack));
  else if (win->current == TAB_PROCESSES && load_proc_page_get_search (win->pages[TAB_PROCESSES]))
    load_proc_page_set_search (win->pages[TAB_PROCESSES], FALSE);
  else if (win->current != TAB_RESOURCES)
    set_tab (win, TAB_RESOURCES);
  else
    gtk_window_close (GTK_WINDOW (win->window));
  return TRUE;
}

static gboolean
on_find_key (GtkWidget *widget, GVariant *args, gpointer data)
{
  Win *win = data;

  if (vibeos_page_stack_get_depth (VIBEOS_PAGE_STACK (win->stack)) > 1)
    return FALSE;
  set_tab (win, TAB_PROCESSES);
  load_proc_page_set_search (win->pages[TAB_PROCESSES], TRUE);
  return TRUE;
}

static void
add_keys (Win *win)
{
  GtkEventController *shortcuts = gtk_shortcut_controller_new ();
  GtkShortcutAction *back = gtk_callback_action_new (on_back_key, win, NULL);
  guint keys[][2] = { { GDK_KEY_Escape, 0 }, { GDK_KEY_Left, GDK_ALT_MASK }, { GDK_KEY_Back, 0 } };

  for (guint i = 0; i < G_N_ELEMENTS (keys); i++)
    gtk_shortcut_controller_add_shortcut (GTK_SHORTCUT_CONTROLLER (shortcuts),
                                          gtk_shortcut_new (gtk_keyval_trigger_new (keys[i][0], keys[i][1]),
                                                            g_object_ref (back)));
  g_object_unref (back);
  gtk_shortcut_controller_add_shortcut (GTK_SHORTCUT_CONTROLLER (shortcuts),
                                        gtk_shortcut_new (gtk_keyval_trigger_new (GDK_KEY_f, GDK_CONTROL_MASK),
                                                          gtk_callback_action_new (on_find_key, win, NULL)));
  gtk_widget_add_controller (win->window, shortcuts);
}

static void
on_shown (Win *win)
{
  update_activity (win);
}

/* LOAD_START (load-window.h) */
static gboolean
start_state (gpointer data)
{
  Win *win = g_object_get_data (G_OBJECT (data), "load-win");
  const char *start = g_getenv ("LOAD_START");

  if (!win || !start || !*start)
    return G_SOURCE_REMOVE;
  if (!strcmp (start, "resources"))
    set_tab (win, TAB_RESOURCES);
  else if (!strcmp (start, "processes"))
    set_tab (win, TAB_PROCESSES);
  else if (!strcmp (start, "fs"))
    set_tab (win, TAB_FS);
  else if (!strcmp (start, "search"))
    on_find_key (NULL, NULL, win);
  else if (g_str_has_prefix (start, "search:"))
    {
      on_find_key (NULL, NULL, win);
      load_proc_page_set_query (win->pages[TAB_PROCESSES], start + 7);
    }
  else if (!strcmp (start, "settings"))
    open_settings (win);
  else if (!strcmp (start, "menu"))
    on_more (win->more, win);
  else if (g_str_has_prefix (start, "sheet"))
    {
      int pid = start[5] == ':' ? atoi (start + 6) : getpid ();

      set_tab (win, TAB_PROCESSES);
      open_sheet (win, pid, NULL);
    }
  return G_SOURCE_REMOVE;
}

/* ---- the window ----------------------------------------------------------------------------------------------- */

static void
win_free (gpointer data)
{
  Win *win = data;

  g_clear_handle_id (&win->graph_timer, g_source_remove);
  g_clear_handle_id (&win->proc_timer, g_source_remove);
  g_clear_handle_id (&win->fs_timer, g_source_remove);
  g_clear_handle_id (&win->soon, g_source_remove);
  g_clear_object (&win->sheet);
  if (win->layout)
    {
      g_signal_handlers_disconnect_by_data (win->layout, win);
      g_object_unref (win->layout);
    }
  load_procs_free (win->procs);
  load_sampler_free (win->sampler);
  g_free (win->prefs_path);
  g_free (win);
}

static GtkWidget *
bar_action (Win *win, const char *icon, const char *label, GCallback callback)
{
  GtkWidget *button = vibeos_top_bar_add_action (VIBEOS_TOP_BAR (win->bar), icon);

  gtk_accessible_update_property (GTK_ACCESSIBLE (button), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  g_signal_connect (button, "clicked", callback, win);
  return button;
}

GtkWidget *
load_window_new (GtkApplication *app)
{
  Win *win = g_new0 (Win, 1);
  GtkWidget *window = vibeos_window_new (app);
  GtkWidget *root = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0), *column = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *content = gtk_overlay_new ();
  const LoadProcPageHost proc_host = { on_proc_open, on_proc_changed, win };
  const LoadFsPageHost fs_host = { on_fs_message, win };

  win->window = window;
  g_object_set_data_full (G_OBJECT (window), "load-win", win, win_free);
  /* (a name: "Load" in every language) */
  gtk_window_set_title (GTK_WINDOW (window), "Load");
  gtk_widget_add_css_class (window, "load-window");
  win->layout = g_object_ref (vibeos_layout_get_for_window (GTK_WINDOW (window)));
  win->prefs_path = load_prefs_path ();
  load_prefs_load (&win->prefs, win->prefs_path);
  win->sampler = load_sampler_new ();
  win->procs = load_procs_new ();
  win->current = -1;

  /* the bar: the tab's name, the search on the Processes tab, ⋮ */
  win->bar = vibeos_top_bar_new (tab_title (TAB_RESOURCES));
  win->search = bar_action (win, "load-search-symbolic", _("Search"), G_CALLBACK (on_search));
  win->more = bar_action (win, "vibeos-more-symbolic", _("More options"), G_CALLBACK (on_more));
  gtk_box_append (GTK_BOX (column), win->bar);

  /* the tabs' pages */
  win->pages[TAB_RESOURCES] = load_resources_new (win->sampler);
  win->pages[TAB_PROCESSES] = load_proc_page_new (win->procs, &win->prefs, &proc_host);
  win->pages[TAB_FS] = load_fs_page_new (&fs_host);
  win->tabs = gtk_stack_new ();
  gtk_stack_set_transition_type (GTK_STACK (win->tabs), GTK_STACK_TRANSITION_TYPE_NONE);
  for (int i = 0; i < N_TABS; i++)
    gtk_stack_add_child (GTK_STACK (win->tabs), win->pages[i]);
  gtk_widget_set_vexpand (win->tabs, TRUE);
  gtk_widget_set_hexpand (win->tabs, TRUE);
  gtk_box_append (GTK_BOX (column), win->tabs);

  /* the bottom navigation on a phone, the rail beside the pages on a tablet or in landscape */
  win->nav = vibeos_nav_bar_new ();
  win->rail = vibeos_nav_rail_new ();
  for (int i = 0; i < N_TABS; i++)
    {
      vibeos_nav_bar_append (VIBEOS_NAV_BAR (win->nav), tab_icon (i), tab_title (i));
      vibeos_nav_rail_append (VIBEOS_NAV_RAIL (win->rail), tab_icon (i), tab_title (i));
    }
  g_signal_connect (win->nav, "selected", G_CALLBACK (on_tab_selected), win);
  g_signal_connect (win->rail, "selected", G_CALLBACK (on_tab_selected), win);
  gtk_box_append (GTK_BOX (column), win->nav);
  gtk_widget_set_hexpand (column, TRUE);
  gtk_box_append (GTK_BOX (root), win->rail);
  gtk_box_append (GTK_BOX (root), column);
  gtk_widget_add_css_class (root, "load-main");

  /* Settings over it all; the snackbar over that */
  win->stack = vibeos_page_stack_new ();
  vibeos_page_stack_set_backdrop (VIBEOS_PAGE_STACK (win->stack), VIBEOS_SURFACE_CONTAINER);
  vibeos_page_stack_set_root (VIBEOS_PAGE_STACK (win->stack), root);
  gtk_overlay_set_child (GTK_OVERLAY (content), win->stack);
  win->snackbar = vibeos_snackbar_new ();
  gtk_overlay_add_overlay (GTK_OVERLAY (content), win->snackbar);
  vibeos_window_set_content (GTK_WINDOW (window), content);
  add_keys (win);

  g_signal_connect_swapped (win->layout, "changed", G_CALLBACK (update_layout), win);
  g_signal_connect_swapped (window, "notify::suspended", G_CALLBACK (on_shown), win);
  g_signal_connect_swapped (window, "map", G_CALLBACK (on_shown), win);
  g_signal_connect_swapped (window, "unmap", G_CALLBACK (on_shown), win);
  update_layout (win);
  /* the tab it was left on (GNOME's default: Resources) */
  set_tab (win, win->prefs.tab);
  g_idle_add_full (G_PRIORITY_LOW, start_state, g_object_ref (window), g_object_unref);
  return window;
}
