/* The Processes tab (load-proc-page.h).
 *
 * The list is a GtkListView over a GListStore of items, one a process, through a filter (whose, the search) and a
 * sorter (the column). An update changes the items in place and tells their rows ("updated"), takes the processes
 * that went out and puts the new ones in; the filter and the sorter then run again, as GNOME's list re-sorts on each
 * of its updates.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-proc-page.h"
#include "load-format.h"
#include "load-icons.h"

#include <glib/gi18n.h>
#include <math.h>
#include <spongy-gtk.h>
#include <string.h>
#include <unistd.h>
#include <vibeos.h>

/* the columns' widths, dp; the name takes what is left */
#define W_ICON      28
#define W_CPU       46
#define W_MEMORY    74
#define W_PID       66
#define W_USER      100
#define W_STATUS    116
#define W_TIME      80
#define W_PRIORITY  84
#define MAX_WIDTH   1040

/* ---- an item: a process's values as the last update read them ------------------------------------------------- */

#define LOAD_TYPE_PROC_ITEM (load_proc_item_get_type ())
G_DECLARE_FINAL_TYPE (LoadProcItem, load_proc_item, LOAD, PROC_ITEM, GObject)

struct _LoadProcItem {
  GObject  parent_instance;
  LoadProc proc;                /* (its strings its own) */
  GIcon   *icon;
};

G_DEFINE_FINAL_TYPE (LoadProcItem, load_proc_item, G_TYPE_OBJECT)

static guint item_updated;

static void
item_clear_strings (LoadProcItem *item)
{
  g_clear_pointer (&item->proc.user, g_free);
  g_clear_pointer (&item->proc.name, g_free);
  g_clear_pointer (&item->proc.cmdline, g_free);
}

static void
load_proc_item_finalize (GObject *object)
{
  LoadProcItem *item = LOAD_PROC_ITEM (object);

  item_clear_strings (item);
  g_clear_object (&item->icon);
  G_OBJECT_CLASS (load_proc_item_parent_class)->finalize (object);
}

static void
load_proc_item_class_init (LoadProcItemClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = load_proc_item_finalize;
  item_updated = g_signal_new ("updated", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                               G_TYPE_NONE, 0);
}

static void
load_proc_item_init (LoadProcItem *item)
{
}

static void
item_set (LoadProcItem *item, const LoadProc *proc)
{
  gboolean same_name = item->proc.name && !g_strcmp0 (item->proc.name, proc->name);

  item_clear_strings (item);
  item->proc = *proc;
  item->proc.user = g_strdup (proc->user);
  item->proc.name = g_strdup (proc->name);
  item->proc.cmdline = g_strdup (proc->cmdline);
  /* (an exec(3) can change what it runs) */
  if (!same_name || !item->icon)
    {
      g_clear_object (&item->icon);
      item->icon = load_proc_icon (proc);
    }
}

/* ---- the page ------------------------------------------------------------------------------------------------- */

typedef struct {
  GtkWidget        *box, *search, *entry, *chips[2], *header, *heads[LOAD_N_SORTS], *arrows[LOAD_N_SORTS];
  GtkWidget        *view, *scroll, *empty;
  GListStore       *store;
  GtkFilterListModel *filtered;
  GtkSortListModel *sorted;
  GtkCustomFilter  *filter;
  GtkCustomSorter  *sorter;
  GHashTable       *items;      /* pid -> LoadProcItem (the store's) */
  GHashTable       *rows;       /* the rows' widgets now set up */
  LoadProcs        *procs;
  LoadPrefs        *prefs;
  LoadProcPageHost  host;
  char             *query;      /* casefolded, NULL for none */
  guint             uid;
  gboolean          wide;
} Page;

typedef struct {
  Page         *page;
  GtkWidget    *button, *icon, *name, *sub, *user, *status, *time, *priority, *cpu, *memory, *pid;
  LoadProcItem *item;
  gulong        handler;
} Row;

static Page *
page_of (GtkWidget *widget)
{
  return g_object_get_data (G_OBJECT (widget), "load-proc-page");
}

static gboolean
filter_func (gpointer object, gpointer data)
{
  Page *page = data;

  return load_proc_matches (&LOAD_PROC_ITEM (object)->proc, page->prefs->show, page->uid, page->query);
}

static int
sort_func (gconstpointer a, gconstpointer b, gpointer data)
{
  Page *page = data;

  return load_proc_compare (&LOAD_PROC_ITEM ((gpointer) a)->proc, &LOAD_PROC_ITEM ((gpointer) b)->proc,
                            page->prefs->sort, page->prefs->descending);
}

/* ---- a row ---------------------------------------------------------------------------------------------------- */

static void
set_label (GtkWidget *label, const char *text)
{
  if (g_strcmp0 (gtk_label_get_text (GTK_LABEL (label)), text ? text : ""))
    gtk_label_set_text (GTK_LABEL (label), text ? text : "");
}

static char *
priority_text (const LoadProc *proc)
{
  /* TRANSLATORS: a process's priority and its nice value, "Normal (0)" */
  return g_strdup_printf (_("%s (%d)"), load_priority_name (proc->nice), proc->nice);
}

static void
row_fill (Row *row)
{
  Page *page = row->page;
  const LoadProc *proc = &row->item->proc;
  const LoadPrefs *prefs = page->prefs;
  g_autofree char *cpu = load_format_cpu (proc->cpu), *memory = load_format_size (proc->memory);
  g_autofree char *pid = g_strdup_printf ("%d", proc->pid);
  g_autofree char *time = load_format_duration (proc->cpu_ticks, load_procs_ticks (page->procs));
  g_autofree char *priority = priority_text (proc);
  g_autofree char *label = NULL;
  const char *status = load_status_name (proc->state);
  g_autoptr(GString) sub = g_string_new (NULL);

  set_label (row->name, proc->name);
  set_label (row->cpu, cpu);
  set_label (row->memory, memory);
  set_label (row->pid, pid);
  gtk_image_set_from_gicon (GTK_IMAGE (row->icon), row->item->icon);
  /* an app's icon whole; the cog and the chip of a process with none smaller, in the text's colour */
  {
    gboolean generic = G_IS_THEMED_ICON (row->item->icon)
                       && g_str_has_prefix (g_themed_icon_get_names (G_THEMED_ICON (row->item->icon))[0], "load-");

    gtk_image_set_pixel_size (GTK_IMAGE (row->icon), generic ? 18 : W_ICON);
    if (generic)
      gtk_widget_add_css_class (row->icon, "generic");
    else
      gtk_widget_remove_css_class (row->icon, "generic");
  }
  /* the extra columns: columns, or the line under the name */
  gtk_widget_set_visible (row->user, page->wide && prefs->col_user);
  gtk_widget_set_visible (row->status, page->wide && prefs->col_status);
  gtk_widget_set_visible (row->time, page->wide && prefs->col_cpu_time);
  gtk_widget_set_visible (row->priority, page->wide && prefs->col_priority);
  if (page->wide)
    {
      set_label (row->user, proc->user);
      set_label (row->status, status);
      set_label (row->time, time);
      set_label (row->priority, priority);
    }
  else
    {
      const char *parts[4] = { prefs->col_user ? proc->user : NULL, prefs->col_status ? status : NULL,
                               prefs->col_cpu_time ? time : NULL, prefs->col_priority ? priority : NULL };

      for (int i = 0; i < 4; i++)
        if (parts[i])
          g_string_append_printf (sub, "%s%s", sub->len ? " · " : "", parts[i]);
    }
  set_label (row->sub, sub->str);
  gtk_widget_set_visible (row->sub, sub->len > 0);
  if (sub->len)
    gtk_widget_add_css_class (row->button, "two-line");
  else
    gtk_widget_remove_css_class (row->button, "two-line");
  /* TRANSLATORS: a process in the list, for a screen reader: its name, PID, CPU and memory */
  label = g_strdup_printf (_("%s, PID %d, CPU %s%%, memory %s"), proc->name, proc->pid, cpu, memory);
  gtk_accessible_update_property (GTK_ACCESSIBLE (row->button), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
}

static void
on_item_updated (LoadProcItem *item, Row *row)
{
  row_fill (row);
}

static void
on_row_clicked (GtkWidget *button, Row *row)
{
  if (row->item && row->page->host.open)
    row->page->host.open (row->item->proc.pid, button, row->page->host.data);
}

static GtkWidget *
cell (const char *css, int width, float xalign)
{
  GtkWidget *label = gtk_label_new (NULL);

  gtk_widget_add_css_class (label, "load-cell");
  if (css)
    gtk_widget_add_css_class (label, css);
  gtk_label_set_xalign (GTK_LABEL (label), xalign);
  gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
  gtk_label_set_single_line_mode (GTK_LABEL (label), TRUE);
  if (width > 0)
    {
      gtk_widget_set_size_request (label, width, -1);
      gtk_label_set_max_width_chars (GTK_LABEL (label), 1);
    }
  return label;
}

static void
row_free (gpointer data)
{
  g_free (data);
}

static void
on_setup (GtkListItemFactory *factory, GtkListItem *list_item, Page *page)
{
  Row *row = g_new0 (Row, 1);
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0), *names = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);

  row->page = page;
  row->icon = gtk_image_new ();
  gtk_image_set_pixel_size (GTK_IMAGE (row->icon), W_ICON);
  gtk_widget_set_size_request (row->icon, W_ICON, W_ICON);
  gtk_widget_add_css_class (row->icon, "load-proc-icon");
  row->name = cell ("load-proc-name", 0, 0);
  row->sub = cell ("load-proc-sub", 0, 0);
  gtk_widget_set_hexpand (names, TRUE);
  gtk_widget_set_valign (names, GTK_ALIGN_CENTER);
  gtk_box_append (GTK_BOX (names), row->name);
  gtk_box_append (GTK_BOX (names), row->sub);
  row->user = cell ("load-proc-extra", W_USER, 0);
  row->status = cell ("load-proc-extra", W_STATUS, 0);
  row->time = cell ("load-proc-number", W_TIME, 1);
  row->priority = cell ("load-proc-extra", W_PRIORITY, 0);
  row->cpu = cell ("load-proc-number", W_CPU, 1);
  row->memory = cell ("load-proc-number", W_MEMORY, 1);
  row->pid = cell ("load-proc-number", W_PID, 1);
  gtk_box_append (GTK_BOX (box), row->icon);
  gtk_box_append (GTK_BOX (box), names);
  gtk_box_append (GTK_BOX (box), row->user);
  gtk_box_append (GTK_BOX (box), row->status);
  gtk_box_append (GTK_BOX (box), row->time);
  gtk_box_append (GTK_BOX (box), row->priority);
  gtk_box_append (GTK_BOX (box), row->cpu);
  gtk_box_append (GTK_BOX (box), row->memory);
  gtk_box_append (GTK_BOX (box), row->pid);
  gtk_widget_add_css_class (box, "load-proc-cells");
  row->button = vibeos_pressable_new (box);
  vibeos_pressable_set_ripple (VIBEOS_PRESSABLE (row->button), VIBEOS_RIPPLE_BOUNDED, 0);
  gtk_widget_add_css_class (row->button, "load-proc-row");
  g_signal_connect (row->button, "clicked", G_CALLBACK (on_row_clicked), row);
  g_object_set_data_full (G_OBJECT (row->button), "load-row", row, row_free);
  gtk_list_item_set_child (list_item, row->button);
  gtk_list_item_set_activatable (list_item, FALSE);
  gtk_list_item_set_focusable (list_item, FALSE);
  g_hash_table_add (page->rows, row);
}

static void
on_bind (GtkListItemFactory *factory, GtkListItem *list_item, Page *page)
{
  Row *row = g_object_get_data (G_OBJECT (gtk_list_item_get_child (list_item)), "load-row");

  row->item = gtk_list_item_get_item (list_item);
  row->handler = g_signal_connect (row->item, "updated", G_CALLBACK (on_item_updated), row);
  row_fill (row);
}

static void
on_unbind (GtkListItemFactory *factory, GtkListItem *list_item, Page *page)
{
  Row *row = g_object_get_data (G_OBJECT (gtk_list_item_get_child (list_item)), "load-row");

  if (row->item)
    g_clear_signal_handler (&row->handler, row->item);
  row->item = NULL;
}

static void
on_teardown (GtkListItemFactory *factory, GtkListItem *list_item, Page *page)
{
  GtkWidget *child = gtk_list_item_get_child (list_item);

  if (child)
    g_hash_table_remove (page->rows, g_object_get_data (G_OBJECT (child), "load-row"));
}

static void
refill_rows (Page *page)
{
  GHashTableIter iter;
  gpointer key;

  g_hash_table_iter_init (&iter, page->rows);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    if (((Row *) key)->item)
      row_fill (key);
}

/* ---- the headings: the columns, a tap sorts by one ------------------------------------------------------------ */

static void
sync_headings (Page *page)
{
  const LoadPrefs *prefs = page->prefs;
  gboolean shown[LOAD_N_SORTS] = { TRUE, TRUE, TRUE, TRUE, page->wide && prefs->col_user,
                                   page->wide && prefs->col_status, page->wide && prefs->col_cpu_time,
                                   page->wide && prefs->col_priority };

  for (int s = 0; s < LOAD_N_SORTS; s++)
    {
      gboolean current = prefs->sort == s;

      gtk_widget_set_visible (page->heads[s], shown[s]);
      gtk_widget_set_visible (page->arrows[s], current);
      gtk_image_set_from_icon_name (GTK_IMAGE (page->arrows[s]),
                                    prefs->descending ? "load-sort-down-symbolic" : "load-sort-up-symbolic");
      if (current)
        gtk_widget_add_css_class (page->heads[s], "sorted");
      else
        gtk_widget_remove_css_class (page->heads[s], "sorted");
      gtk_accessible_update_state (GTK_ACCESSIBLE (page->heads[s]), GTK_ACCESSIBLE_STATE_SELECTED, current, -1);
    }
}

static void
resort (Page *page)
{
  gtk_sorter_changed (GTK_SORTER (page->sorter), GTK_SORTER_CHANGE_DIFFERENT);
}

static void
on_heading (GtkWidget *button, Page *page)
{
  LoadSort sort = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (button), "load-sort"));

  /* the same column again: the other way round; another: its own way first (the numbers biggest first) */
  if (page->prefs->sort == (int) sort)
    page->prefs->descending = !page->prefs->descending;
  else
    {
      page->prefs->sort = sort;
      page->prefs->descending = load_sort_descending (sort);
    }
  sync_headings (page);
  resort (page);
  if (page->host.changed)
    page->host.changed (page->host.data);
}

static const char *
heading_name (LoadSort sort)
{
  switch (sort)
    {
    case LOAD_SORT_NAME:
      /* TRANSLATORS: the process list's columns' headings, short: on a phone the name has some 110 dp */
      return _("Name");
    case LOAD_SORT_CPU:
      /* xgettext:no-c-format */
      return _("% CPU");
    case LOAD_SORT_MEMORY:
      return _("Memory");
    case LOAD_SORT_PID:
      /* TRANSLATORS: the process's ID */
      return _("PID");
    case LOAD_SORT_USER:
      return _("User");
    case LOAD_SORT_STATUS:
      return _("Status");
    case LOAD_SORT_CPU_TIME:
      return _("CPU Time");
    default:
      return _("Priority");
    }
}

static GtkWidget *
heading (Page *page, LoadSort sort, int width, gboolean end)
{
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2), *label = gtk_label_new (heading_name (sort));
  GtkWidget *button;
  g_autofree char *described = NULL;

  gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
  gtk_label_set_xalign (GTK_LABEL (label), end ? 1 : 0);
  gtk_widget_set_hexpand (label, TRUE);
  page->arrows[sort] = gtk_image_new ();
  gtk_image_set_pixel_size (GTK_IMAGE (page->arrows[sort]), 12);
  if (end)
    {
      gtk_box_append (GTK_BOX (box), page->arrows[sort]);
      gtk_box_append (GTK_BOX (box), label);
    }
  else
    {
      gtk_box_append (GTK_BOX (box), label);
      gtk_box_append (GTK_BOX (box), page->arrows[sort]);
    }
  button = vibeos_pressable_new (box);
  vibeos_pressable_set_ripple (VIBEOS_PRESSABLE (button), VIBEOS_RIPPLE_BOUNDED, 8);
  gtk_widget_add_css_class (button, "load-heading");
  if (width > 0)
    gtk_widget_set_size_request (button, width, -1);
  else
    gtk_widget_set_hexpand (button, TRUE);
  /* TRANSLATORS: a column's heading for a screen reader: tapping it sorts the list by that column */
  described = g_strdup_printf (_("Sort by %s"), heading_name (sort));
  gtk_accessible_update_property (GTK_ACCESSIBLE (button), GTK_ACCESSIBLE_PROPERTY_LABEL, described, -1);
  g_object_set_data (G_OBJECT (button), "load-sort", GINT_TO_POINTER (sort));
  g_signal_connect (button, "clicked", G_CALLBACK (on_heading), page);
  page->heads[sort] = button;
  return button;
}

/* ---- whose, the search ---------------------------------------------------------------------------------------- */

static void
sync_empty (Page *page)
{
  gtk_widget_set_visible (page->empty, g_list_model_get_n_items (G_LIST_MODEL (page->sorted)) == 0);
}

static void
refilter (Page *page)
{
  gtk_filter_changed (GTK_FILTER (page->filter), GTK_FILTER_CHANGE_DIFFERENT);
  sync_empty (page);
}

static void
sync_chips (Page *page)
{
  for (int i = 0; i < 2; i++)
    {
      gboolean on = page->prefs->show == (i == 0 ? LOAD_SHOW_MINE : LOAD_SHOW_ALL);

      if (on)
        gtk_widget_add_css_class (page->chips[i], "selected");
      else
        gtk_widget_remove_css_class (page->chips[i], "selected");
      gtk_accessible_update_state (GTK_ACCESSIBLE (page->chips[i]), GTK_ACCESSIBLE_STATE_PRESSED, on, -1);
    }
}

static void
on_chip (GtkWidget *chip, Page *page)
{
  int show = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (chip), "load-show"));

  if (page->prefs->show == show)
    return;
  page->prefs->show = show;
  sync_chips (page);
  refilter (page);
  if (page->host.changed)
    page->host.changed (page->host.data);
}

static GtkWidget *
chip (Page *page, const char *text, int show)
{
  GtkWidget *label = gtk_label_new (text), *button = vibeos_pressable_new (label);

  gtk_widget_add_css_class (button, "vibeos-chip");
  vibeos_pressable_set_ripple (VIBEOS_PRESSABLE (button), VIBEOS_RIPPLE_BOUNDED, 8);
  g_object_set_data (G_OBJECT (button), "load-show", GINT_TO_POINTER (show));
  g_signal_connect (button, "clicked", G_CALLBACK (on_chip), page);
  return button;
}

static void
on_query (GtkEditable *entry, Page *page)
{
  g_autofree char *trimmed = g_strstrip (g_strdup (gtk_editable_get_text (entry)));

  g_free (page->query);
  page->query = *trimmed ? g_utf8_casefold (trimmed, -1) : NULL;
  refilter (page);
}

static void
on_clear (GtkWidget *button, Page *page)
{
  if (*gtk_editable_get_text (GTK_EDITABLE (page->entry)))
    gtk_editable_set_text (GTK_EDITABLE (page->entry), "");
  else
    load_proc_page_set_search (page->box, FALSE);
}

static GtkWidget *
search_field (Page *page)
{
  GtkWidget *field = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *glass = gtk_image_new_from_icon_name ("load-search-symbolic");
  GtkWidget *close = gtk_image_new_from_icon_name ("load-close-symbolic"), *clear;

  gtk_widget_add_css_class (field, "vibeos-search-field");
  gtk_widget_add_css_class (field, "load-search-field");
  gtk_image_set_pixel_size (GTK_IMAGE (glass), 20);
  gtk_widget_add_css_class (glass, "load-search-glass");
  gtk_box_append (GTK_BOX (field), glass);
  page->entry = gtk_text_new ();
  /* (GNOME's words) */
  gtk_text_set_placeholder_text (GTK_TEXT (page->entry), _("Search processes and users"));
  gtk_text_set_input_hints (GTK_TEXT (page->entry), GTK_INPUT_HINT_NO_SPELLCHECK | GTK_INPUT_HINT_LOWERCASE);
  gtk_widget_set_hexpand (page->entry, TRUE);
  gtk_widget_set_valign (page->entry, GTK_ALIGN_CENTER);
  gtk_accessible_update_property (GTK_ACCESSIBLE (page->entry), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _("Search processes and users"), -1);
  g_signal_connect (page->entry, "changed", G_CALLBACK (on_query), page);
  gtk_box_append (GTK_BOX (field), page->entry);
  gtk_image_set_pixel_size (GTK_IMAGE (close), 20);
  clear = vibeos_pressable_new (close);
  gtk_widget_set_size_request (clear, 48, 48);
  gtk_widget_set_valign (clear, GTK_ALIGN_CENTER);
  vibeos_pressable_set_ripple (VIBEOS_PRESSABLE (clear), VIBEOS_RIPPLE_CIRCLE, 20);
  gtk_widget_add_css_class (clear, "load-search-clear");
  gtk_accessible_update_property (GTK_ACCESSIBLE (clear), GTK_ACCESSIBLE_PROPERTY_LABEL, _("Clear query"), -1);
  g_signal_connect (clear, "clicked", G_CALLBACK (on_clear), page);
  gtk_box_append (GTK_BOX (field), clear);
  page->search = vibeos_search_clamp_new (field);
  gtk_widget_add_css_class (page->search, "load-search");
  gtk_widget_set_visible (page->search, FALSE);
  return page->search;
}

/* ---- the page ------------------------------------------------------------------------------------------------- */

static void
page_free (gpointer data)
{
  Page *page = data;

  g_hash_table_unref (page->items);
  g_hash_table_unref (page->rows);
  g_object_unref (page->sorted);
  g_free (page->query);
  g_free (page);
}

GtkWidget *
load_proc_page_new (LoadProcs *procs, LoadPrefs *prefs, const LoadProcPageHost *host)
{
  Page *page = g_new0 (Page, 1);
  GtkWidget *chips = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8), *column = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *overlay = gtk_overlay_new ();
  GtkListItemFactory *factory = gtk_signal_list_item_factory_new ();

  page->procs = procs;
  page->prefs = prefs;
  page->host = *host;
  page->uid = getuid ();
  page->items = g_hash_table_new (g_direct_hash, g_direct_equal);
  page->rows = g_hash_table_new (g_direct_hash, g_direct_equal);
  page->box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class (page->box, "load-procs");
  g_object_set_data_full (G_OBJECT (page->box), "load-proc-page", page, page_free);

  gtk_box_append (GTK_BOX (column), search_field (page));
  /* whose: GNOME's "My Processes" and "All Processes" */
  page->chips[0] = chip (page, _("My processes"), LOAD_SHOW_MINE);
  page->chips[1] = chip (page, _("All processes"), LOAD_SHOW_ALL);
  gtk_box_append (GTK_BOX (chips), page->chips[0]);
  gtk_box_append (GTK_BOX (chips), page->chips[1]);
  gtk_widget_add_css_class (chips, "load-chips");
  gtk_box_append (GTK_BOX (column), chips);

  /* the headings over the columns, the icon's room left empty under the name's */
  page->header = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class (page->header, "load-headings");
  gtk_box_append (GTK_BOX (page->header), heading (page, LOAD_SORT_NAME, 0, FALSE));
  gtk_box_append (GTK_BOX (page->header), heading (page, LOAD_SORT_USER, W_USER, FALSE));
  gtk_box_append (GTK_BOX (page->header), heading (page, LOAD_SORT_STATUS, W_STATUS, FALSE));
  gtk_box_append (GTK_BOX (page->header), heading (page, LOAD_SORT_CPU_TIME, W_TIME, TRUE));
  gtk_box_append (GTK_BOX (page->header), heading (page, LOAD_SORT_PRIORITY, W_PRIORITY, FALSE));
  gtk_box_append (GTK_BOX (page->header), heading (page, LOAD_SORT_CPU, W_CPU, TRUE));
  gtk_box_append (GTK_BOX (page->header), heading (page, LOAD_SORT_MEMORY, W_MEMORY, TRUE));
  gtk_box_append (GTK_BOX (page->header), heading (page, LOAD_SORT_PID, W_PID, TRUE));
  gtk_box_append (GTK_BOX (column), page->header);

  /* the list */
  page->store = g_list_store_new (LOAD_TYPE_PROC_ITEM);
  page->filter = gtk_custom_filter_new (filter_func, page, NULL);
  page->filtered = gtk_filter_list_model_new (G_LIST_MODEL (page->store), GTK_FILTER (page->filter));
  page->sorter = gtk_custom_sorter_new (sort_func, page, NULL);
  page->sorted = gtk_sort_list_model_new (G_LIST_MODEL (page->filtered), GTK_SORTER (page->sorter));
  g_signal_connect (factory, "setup", G_CALLBACK (on_setup), page);
  g_signal_connect (factory, "bind", G_CALLBACK (on_bind), page);
  g_signal_connect (factory, "unbind", G_CALLBACK (on_unbind), page);
  g_signal_connect (factory, "teardown", G_CALLBACK (on_teardown), page);
  page->view = gtk_list_view_new (GTK_SELECTION_MODEL (gtk_no_selection_new (G_LIST_MODEL (
                                    g_object_ref (page->sorted)))), factory);
  gtk_widget_add_css_class (page->view, "load-proc-list");
  gtk_accessible_update_property (GTK_ACCESSIBLE (page->view), GTK_ACCESSIBLE_PROPERTY_LABEL, _("Processes"), -1);
  page->scroll = spongy_scroll_view_new ();
  spongy_scroll_view_set_child (SPONGY_SCROLL_VIEW (page->scroll), page->view);
  gtk_widget_set_vexpand (page->scroll, TRUE);
  gtk_overlay_set_child (GTK_OVERLAY (overlay), page->scroll);
  page->empty = gtk_label_new (_("No processes found"));
  gtk_widget_add_css_class (page->empty, "load-empty");
  gtk_widget_set_valign (page->empty, GTK_ALIGN_START);
  gtk_widget_set_halign (page->empty, GTK_ALIGN_CENTER);
  gtk_widget_set_can_target (page->empty, FALSE);
  gtk_overlay_add_overlay (GTK_OVERLAY (overlay), page->empty);
  gtk_widget_set_vexpand (overlay, TRUE);
  gtk_box_append (GTK_BOX (column), overlay);

  gtk_box_append (GTK_BOX (page->box), vibeos_clamp_new (column, MAX_WIDTH));
  gtk_widget_set_vexpand (gtk_widget_get_last_child (page->box), TRUE);
  sync_chips (page);
  sync_headings (page);
  sync_empty (page);
  return page->box;
}

void
load_proc_page_update (GtkWidget *widget)
{
  Page *page = page_of (widget);
  GPtrArray *list = load_procs_list (page->procs);
  g_autoptr(GPtrArray) added = g_ptr_array_new_with_free_func (g_object_unref);
  guint n = g_list_model_get_n_items (G_LIST_MODEL (page->store));
  GtkAdjustment *adjustment = spongy_scroll_view_get_vadjustment (SPONGY_SCROLL_VIEW (page->scroll));
  gboolean at_top = !adjustment || gtk_adjustment_get_value (adjustment) < 1;

  /* the processes that went (or whose PID is another's now), from the end */
  for (guint i = n; i-- > 0;)
    {
      g_autoptr(LoadProcItem) item = g_list_model_get_item (G_LIST_MODEL (page->store), i);
      LoadProc *proc = load_procs_get (page->procs, item->proc.pid);

      if (!proc || proc->start_ticks != item->proc.start_ticks)
        {
          g_hash_table_remove (page->items, GINT_TO_POINTER (item->proc.pid));
          g_list_store_remove (page->store, i);
        }
    }
  /* the ones still there with their values new, and the new ones */
  for (guint i = 0; i < list->len; i++)
    {
      LoadProc *proc = list->pdata[i];
      LoadProcItem *item = g_hash_table_lookup (page->items, GINT_TO_POINTER (proc->pid));

      if (item)
        {
          item_set (item, proc);
          g_signal_emit (item, item_updated, 0);
          continue;
        }
      item = g_object_new (LOAD_TYPE_PROC_ITEM, NULL);
      item_set (item, proc);
      g_hash_table_insert (page->items, GINT_TO_POINTER (proc->pid), item);
      g_ptr_array_add (added, item);
    }
  if (added->len)
    g_list_store_splice (page->store, g_list_model_get_n_items (G_LIST_MODEL (page->store)), 0, added->pdata,
                         added->len);
  /* the values changed: the filter (the active ones, a search for a name) and the order again */
  refilter (page);
  resort (page);
  /* a list read from its top stays at its top: the busiest first, as they are now. (A list view keeps the row that
   * was first in sight there, wherever the new order put it: one scrolled down keeps its place so.) */
  if (at_top && g_list_model_get_n_items (G_LIST_MODEL (page->sorted)))
    gtk_list_view_scroll_to (GTK_LIST_VIEW (page->view), 0, GTK_LIST_SCROLL_NONE, NULL);
}

void
load_proc_page_set_search (GtkWidget *widget, gboolean open)
{
  Page *page = page_of (widget);

  if (open == gtk_widget_get_visible (page->search))
    {
      if (open)
        gtk_widget_grab_focus (page->entry);
      return;
    }
  gtk_widget_set_visible (page->search, open);
  if (open)
    gtk_widget_grab_focus (page->entry);
  else
    gtk_editable_set_text (GTK_EDITABLE (page->entry), "");
}

void
load_proc_page_set_query (GtkWidget *widget, const char *query)
{
  Page *page = page_of (widget);

  load_proc_page_set_search (widget, TRUE);
  gtk_editable_set_text (GTK_EDITABLE (page->entry), query);
  gtk_editable_set_position (GTK_EDITABLE (page->entry), -1);
}

gboolean
load_proc_page_get_search (GtkWidget *widget)
{
  return gtk_widget_get_visible (page_of (widget)->search);
}

void
load_proc_page_set_wide (GtkWidget *widget, gboolean wide)
{
  Page *page = page_of (widget);

  if (page->wide == wide)
    return;
  page->wide = wide;
  sync_headings (page);
  refill_rows (page);
}

void
load_proc_page_prefs_changed (GtkWidget *widget)
{
  Page *page = page_of (widget);

  sync_chips (page);
  sync_headings (page);
  refill_rows (page);
  refilter (page);
  resort (page);
}

guint
load_proc_page_count (GtkWidget *widget)
{
  return g_list_model_get_n_items (G_LIST_MODEL (page_of (widget)->sorted));
}
