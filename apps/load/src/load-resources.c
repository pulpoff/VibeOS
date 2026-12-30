/* The Resources tab (load-resources.h): GNOME System Monitor's resources view (interface.ui's CPU, Memory and Swap,
 * Network and Disk expanders, load-graph.cpp's legends), as VibeOS cards.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-resources.h"
#include "load-format.h"
#include "load-graph.h"

#include <glib/gi18n.h>
#include <math.h>
#include <spongy-gtk.h>
#include <string.h>
#include <vibeos.h>

#define COLUMN     720          /* dp: one column's widest, on a wide window */
#define WIDE       1240         /* two columns' */
#define DOT        12           /* dp: a legend's colour dot */
#define CORE_WIDTH 2.0          /* dp: a core's line */
#define WIDE_LINE  2.5          /* the total's, and the two-series graphs' lines */

typedef struct _Res Res;

/* a legend's entry: its series' colour, name and value now, and a line under them on the wide entries */
typedef struct {
  Res       *res;
  GtkWidget *button, *dot, *name, *value, *extra, *extra_value;
  LoadGraph *graph;
  int        series;
  GdkRGBA    color;
  VibeosColor role;             /* its colour: a theme role, */
  int        core;              /* or a core's hue (-1: not a core) */
} Entry;

struct _Res {
  GtkWidget   *scroll, *grid, *cards[4];
  LoadGraph   *graphs[4];
  GtkWidget   *cpu_value;
  GPtrArray   *entries;
  Entry       *total, **cores, *mem, *swap, *rx, *tx, *rd, *wr;
  GtkWidget  **cluster_labels;
  LoadSampler *sampler;
  int          n_cpus, columns;
  gulong       theme_handler;
};

/* ---- colours -------------------------------------------------------------------------------------------------- */

static void
rgb_to_hsl (const GdkRGBA *c, double *h, double *s, double *l)
{
  double r = c->red, g = c->green, b = c->blue, hi = MAX (r, MAX (g, b)), lo = MIN (r, MIN (g, b)), d = hi - lo;

  *l = (hi + lo) / 2;
  *s = d == 0 ? 0 : d / (1 - fabs (2 * *l - 1));
  if (d == 0)
    *h = 0;
  else if (hi == r)
    *h = 60 * fmod ((g - b) / d + 6, 6);
  else if (hi == g)
    *h = 60 * ((b - r) / d + 2);
  else
    *h = 60 * ((r - g) / d + 4);
}

static GdkRGBA
hsl_to_rgb (double h, double s, double l)
{
  double c = (1 - fabs (2 * l - 1)) * s, x = c * (1 - fabs (fmod (h / 60, 2) - 1)), m = l - c / 2, r, g, b;

  h = fmod (h + 360, 360);
  if (h < 60)
    r = c, g = x, b = 0;
  else if (h < 120)
    r = x, g = c, b = 0;
  else if (h < 180)
    r = 0, g = c, b = x;
  else if (h < 240)
    r = 0, g = x, b = c;
  else if (h < 300)
    r = x, g = 0, b = c;
  else
    r = c, g = 0, b = x;
  return (GdkRGBA) { r + m, g + m, b + m, 1 };
}

/* core `i` of `n`: hues round the wheel from the theme's primary, light enough on a dark theme and dark enough on a
 * light one to stand out from the plot, as GNOME's palette of CPU colours does */
static GdkRGBA
core_color (int i, int n)
{
  GdkRGBA primary = vibeos_color (VIBEOS_PRIMARY);
  gboolean dark = vibeos_theme_get_dark (vibeos_theme_get_default ());
  double h, s, l;

  rgb_to_hsl (&primary, &h, &s, &l);
  return hsl_to_rgb (h + 360.0 * i / MAX (n, 1), CLAMP (MAX (s, 0.55), 0.55, 0.8), dark ? 0.66 : 0.44);
}

static GdkRGBA
entry_color (Entry *entry)
{
  if (entry->core >= 0)
    return core_color (entry->core, entry->res->n_cpus);
  return vibeos_color (entry->role);
}

static void
apply_colors (Res *res)
{
  for (guint i = 0; i < res->entries->len; i++)
    {
      Entry *entry = res->entries->pdata[i];

      entry->color = entry_color (entry);
      load_graph_set_color (entry->graph, entry->series, &entry->color);
      gtk_widget_queue_draw (entry->dot);
    }
}

/* ---- the legend's entries ------------------------------------------------------------------------------------- */

static void
draw_dot (GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer data)
{
  Entry *entry = data;
  gboolean shown = load_graph_get_visible (entry->graph, entry->series);
  double r = MIN (width, height) / 2.0;

  gdk_cairo_set_source_rgba (cr, &entry->color);
  if (shown)
    {
      cairo_arc (cr, width / 2.0, height / 2.0, r, 0, 2 * G_PI);
      cairo_fill (cr);
    }
  else
    {
      /* hidden: a ring */
      cairo_set_line_width (cr, 2);
      cairo_arc (cr, width / 2.0, height / 2.0, r - 1, 0, 2 * G_PI);
      cairo_stroke (cr);
    }
}

static void
set_text (GtkWidget *label, const char *text)
{
  if (label && g_strcmp0 (gtk_label_get_text (GTK_LABEL (label)), text ? text : ""))
    gtk_label_set_text (GTK_LABEL (label), text ? text : "");
}

static void
entry_sync (Entry *entry)
{
  gboolean shown = load_graph_get_visible (entry->graph, entry->series);

  if (shown)
    gtk_widget_remove_css_class (entry->button, "load-entry-off");
  else
    gtk_widget_add_css_class (entry->button, "load-entry-off");
  gtk_accessible_update_state (GTK_ACCESSIBLE (entry->button), GTK_ACCESSIBLE_STATE_PRESSED, shown, -1);
  gtk_widget_queue_draw (entry->dot);
}

static void
on_entry_clicked (GtkWidget *button, Entry *entry)
{
  load_graph_set_visible (entry->graph, entry->series, !load_graph_get_visible (entry->graph, entry->series));
  entry_sync (entry);
}

static GtkWidget *
label (const char *text, const char *css, gboolean expand, float xalign)
{
  GtkWidget *l = gtk_label_new (text);

  gtk_widget_add_css_class (l, css);
  gtk_label_set_xalign (GTK_LABEL (l), xalign);
  gtk_label_set_wrap (GTK_LABEL (l), TRUE);
  gtk_label_set_wrap_mode (GTK_LABEL (l), PANGO_WRAP_WORD_CHAR);
  gtk_widget_set_hexpand (l, expand);
  return l;
}

/* `wide`: an entry on its own line, with a second line (the memory's and the traffic's); else a core's, in a grid */
static Entry *
entry_new (Res *res, LoadGraph *graph, int series, VibeosColor role, int core, const char *name, gboolean wide)
{
  Entry *entry = g_new0 (Entry, 1);
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0), *line = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);

  entry->res = res;
  entry->graph = graph;
  entry->series = series;
  entry->role = role;
  entry->core = core;
  entry->dot = gtk_drawing_area_new ();
  gtk_widget_set_size_request (entry->dot, DOT, DOT);
  gtk_widget_set_valign (entry->dot, GTK_ALIGN_CENTER);
  gtk_widget_add_css_class (entry->dot, "load-dot");
  gtk_drawing_area_set_draw_func (GTK_DRAWING_AREA (entry->dot), draw_dot, entry, NULL);
  entry->name = label (name, "load-entry-name", TRUE, 0);
  entry->value = label ("", "load-entry-value", FALSE, 1);
  gtk_label_set_wrap (GTK_LABEL (entry->name), wide);
  gtk_label_set_wrap (GTK_LABEL (entry->value), wide);
  gtk_box_append (GTK_BOX (line), entry->dot);
  gtk_box_append (GTK_BOX (line), entry->name);
  gtk_box_append (GTK_BOX (line), entry->value);
  gtk_box_append (GTK_BOX (box), line);
  if (wide)
    {
      GtkWidget *second = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);

      entry->extra = label ("", "load-entry-extra", TRUE, 0);
      entry->extra_value = label ("", "load-entry-extra", FALSE, 1);
      gtk_box_append (GTK_BOX (second), entry->extra);
      gtk_box_append (GTK_BOX (second), entry->extra_value);
      gtk_widget_add_css_class (second, "load-entry-second");
      gtk_box_append (GTK_BOX (box), second);
    }
  entry->button = vibeos_pressable_new (box);
  vibeos_pressable_set_ripple (VIBEOS_PRESSABLE (entry->button), VIBEOS_RIPPLE_BOUNDED, 12);
  gtk_widget_add_css_class (entry->button, "load-entry");
  if (wide)
    gtk_widget_add_css_class (entry->button, "wide");
  gtk_accessible_update_property (GTK_ACCESSIBLE (entry->button), GTK_ACCESSIBLE_PROPERTY_LABEL, name,
                                  GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, _("Tap to show or hide it in the graph"), -1);
  g_signal_connect (entry->button, "clicked", G_CALLBACK (on_entry_clicked), entry);
  entry->color = entry_color (entry);
  load_graph_set_color (graph, series, &entry->color);
  g_ptr_array_add (res->entries, entry);
  entry_sync (entry);
  return entry;
}

/* ---- the cards ------------------------------------------------------------------------------------------------ */

static GtkWidget *
card_new (Res *res, const char *title, GtkWidget **value, LoadGraph *graph, GtkWidget **body)
{
  GtkWidget *card = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0), *head = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *name = label (title, "load-card-title", TRUE, 0);
  g_autofree char *described = NULL;

  gtk_widget_add_css_class (card, "vibeos-card");
  gtk_widget_add_css_class (card, "load-card");
  gtk_accessible_update_property (GTK_ACCESSIBLE (name), GTK_ACCESSIBLE_PROPERTY_LEVEL, 2, -1);
  gtk_box_append (GTK_BOX (head), name);
  if (value)
    {
      *value = label ("", "load-card-value", FALSE, 1);
      gtk_box_append (GTK_BOX (head), *value);
    }
  gtk_box_append (GTK_BOX (card), head);
  /* TRANSLATORS: a graph's name for a screen reader; %s is its card's title, "CPU" */
  described = g_strdup_printf (_("%s over the last minute"), title);
  gtk_accessible_update_property (GTK_ACCESSIBLE (graph), GTK_ACCESSIBLE_PROPERTY_LABEL, described, -1);
  gtk_widget_add_css_class (GTK_WIDGET (graph), "load-graph");
  gtk_box_append (GTK_BOX (card), GTK_WIDGET (graph));
  *body = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class (*body, "load-legend");
  gtk_box_append (GTK_BOX (card), *body);
  gtk_widget_set_valign (card, GTK_ALIGN_START);
  return card;
}

static GtkWidget *
core_grid (void)
{
  GtkWidget *flow = gtk_flow_box_new ();

  gtk_flow_box_set_selection_mode (GTK_FLOW_BOX (flow), GTK_SELECTION_NONE);
  gtk_flow_box_set_homogeneous (GTK_FLOW_BOX (flow), TRUE);
  gtk_flow_box_set_min_children_per_line (GTK_FLOW_BOX (flow), 2);
  gtk_flow_box_set_max_children_per_line (GTK_FLOW_BOX (flow), 4);
  gtk_flow_box_set_activate_on_single_click (GTK_FLOW_BOX (flow), FALSE);
  gtk_flow_box_set_row_spacing (GTK_FLOW_BOX (flow), 0);
  gtk_flow_box_set_column_spacing (GTK_FLOW_BOX (flow), 8);
  gtk_widget_add_css_class (flow, "load-cores");
  return flow;
}

static void
flow_add (GtkWidget *flow, GtkWidget *child)
{
  gtk_flow_box_append (GTK_FLOW_BOX (flow), child);
  /* (the child, not its GtkFlowBoxChild, takes the focus and the taps) */
  gtk_widget_set_focusable (gtk_widget_get_parent (child), FALSE);
}

static const char *
cluster_kind_name (LoadClusterKind kind)
{
  switch (kind)
    {
    case LOAD_CLUSTER_EFFICIENCY:
      /* TRANSLATORS: a phone's slower cores (big.LITTLE's LITTLE ones) */
      return _("Efficiency cores");
    case LOAD_CLUSTER_PERFORMANCE:
      /* TRANSLATORS: a phone's faster cores (big.LITTLE's big ones) */
      return _("Performance cores");
    case LOAD_CLUSTER_PRIME:
      /* TRANSLATORS: a phone's fastest cores, one or two */
      return _("Prime cores");
    default:
      return NULL;
    }
}

static void
cluster_text (Res *res, guint index, GString *out)
{
  guint n;
  const LoadCluster *c = &load_sampler_clusters (res->sampler, &n)[index];
  g_autofree char *clock = load_format_clock (c->cur_khz);

  g_string_assign (out, cluster_kind_name (c->kind));
  if (c->core_name)
    g_string_append_printf (out, " · %s", c->core_name);
  if (*clock)
    g_string_append_printf (out, " · %s", clock);
}

static GtkWidget *
cpu_card (Res *res)
{
  LoadGraph *graph = LOAD_GRAPH (load_graph_new (LOAD_GRAPH_PERCENT));
  GtkWidget *body, *card = card_new (res, _("CPU"), &res->cpu_value, graph, &body);
  GtkWidget *flow = core_grid ();
  guint n_clusters;
  const LoadCluster *clusters = load_sampler_clusters (res->sampler, &n_clusters);

  res->graphs[0] = graph;
  /* the cores' lines first, the total's over them */
  res->cores = g_new0 (Entry *, res->n_cpus);
  for (int i = 0; i < res->n_cpus; i++)
    load_graph_add_series (graph, CORE_WIDTH);
  load_graph_add_series (graph, WIDE_LINE + 0.5);
  res->total = entry_new (res, graph, res->n_cpus, VIBEOS_ON_SURFACE, -1, _("Total"), FALSE);
  flow_add (flow, res->total->button);
  gtk_box_append (GTK_BOX (body), flow);
  res->cluster_labels = g_new0 (GtkWidget *, n_clusters);
  for (guint c = 0; c < n_clusters; c++)
    {
      GArray *cpus = clusters[c].cpus;

      if (clusters[c].kind != LOAD_CLUSTER_ONLY)
        {
          g_autoptr(GString) text = g_string_new (NULL);

          cluster_text (res, c, text);
          res->cluster_labels[c] = label (text->str, "load-cluster", TRUE, 0);
          gtk_box_append (GTK_BOX (body), res->cluster_labels[c]);
          flow = core_grid ();
          gtk_box_append (GTK_BOX (body), flow);
        }
      for (guint k = 0; k < cpus->len; k++)
        {
          int cpu = g_array_index (cpus, int, k);
          /* TRANSLATORS: a core in the CPU graph's legend; %d is its number, from 1 */
          g_autofree char *name = g_strdup_printf (_("CPU%d"), cpu + 1);

          res->cores[cpu] = entry_new (res, graph, cpu, VIBEOS_PRIMARY, cpu, name, FALSE);
          flow_add (flow, res->cores[cpu]->button);
        }
    }
  return card;
}

static GtkWidget *
two_card (Res *res, int index, const char *title, LoadGraphScale scale, VibeosColor first, const char *first_name,
          Entry **first_entry, VibeosColor second, const char *second_name, Entry **second_entry)
{
  LoadGraph *graph = LOAD_GRAPH (load_graph_new (scale));
  GtkWidget *body, *card = card_new (res, title, NULL, graph, &body);

  res->graphs[index] = graph;
  load_graph_set_fill (graph, TRUE);
  load_graph_add_series (graph, WIDE_LINE);
  load_graph_add_series (graph, WIDE_LINE);
  *first_entry = entry_new (res, graph, 0, first, -1, first_name, TRUE);
  *second_entry = entry_new (res, graph, 1, second, -1, second_name, TRUE);
  gtk_box_append (GTK_BOX (body), (*first_entry)->button);
  gtk_box_append (GTK_BOX (body), (*second_entry)->button);
  return card;
}

static void
place_cards (Res *res)
{
  for (int i = 0; i < 4; i++)
    {
      /* (held while it is out of the grid) */
      g_object_ref (res->cards[i]);
      if (gtk_widget_get_parent (res->cards[i]))
        gtk_grid_remove (GTK_GRID (res->grid), res->cards[i]);
      if (res->columns == 2)
        gtk_grid_attach (GTK_GRID (res->grid), res->cards[i], i % 2, i / 2, 1, 1);
      else
        gtk_grid_attach (GTK_GRID (res->grid), res->cards[i], 0, i, 1, 1);
      g_object_unref (res->cards[i]);
    }
  vibeos_clamp_set_maximum (VIBEOS_CLAMP (gtk_widget_get_parent (res->grid)), res->columns == 2 ? WIDE : COLUMN);
}

/* ---- the page ------------------------------------------------------------------------------------------------- */

static void
on_scrolled (GtkAdjustment *adjustment, Res *res)
{
  for (int i = 0; i < 4; i++)
    load_graph_check_view (res->graphs[i]);
}

static void
on_theme_changed (VibeosTheme *theme, Res *res)
{
  apply_colors (res);
}

static void
res_free (gpointer data)
{
  Res *res = data;

  g_signal_handler_disconnect (vibeos_theme_get_default (), res->theme_handler);
  g_ptr_array_unref (res->entries);
  g_free (res->cores);
  g_free (res->cluster_labels);
  g_free (res);
}

GtkWidget *
load_resources_new (LoadSampler *sampler)
{
  Res *res = g_new0 (Res, 1);
  GtkWidget *clamp;

  res->sampler = sampler;
  res->n_cpus = load_sampler_n_cpus (sampler);
  res->entries = g_ptr_array_new_with_free_func (g_free);
  res->columns = 1;
  res->grid = gtk_grid_new ();
  gtk_grid_set_column_homogeneous (GTK_GRID (res->grid), TRUE);
  gtk_widget_add_css_class (res->grid, "load-cards");
  res->cards[0] = cpu_card (res);
  res->cards[1] = two_card (res, 1, _("Memory and Swap"), LOAD_GRAPH_PERCENT, VIBEOS_PRIMARY, _("Memory"), &res->mem,
                            VIBEOS_TERTIARY, _("Swap"), &res->swap);
  res->cards[2] = two_card (res, 2, _("Network"), LOAD_GRAPH_RATE, VIBEOS_PRIMARY, _("Receiving"), &res->rx,
                            VIBEOS_TERTIARY, _("Sending"), &res->tx);
  res->cards[3] = two_card (res, 3, _("Disk"), LOAD_GRAPH_RATE, VIBEOS_PRIMARY, _("Reading"), &res->rd,
                            VIBEOS_TERTIARY, _("Writing"), &res->wr);
  clamp = vibeos_clamp_new (res->grid, COLUMN);
  place_cards (res);
  res->scroll = spongy_scroll_view_new ();
  spongy_scroll_view_set_child (SPONGY_SCROLL_VIEW (res->scroll), clamp);
  gtk_widget_set_vexpand (res->scroll, TRUE);
  gtk_widget_set_hexpand (res->scroll, TRUE);
  gtk_widget_add_css_class (res->scroll, "load-page");
  g_signal_connect (spongy_scroll_view_get_vadjustment (SPONGY_SCROLL_VIEW (res->scroll)), "value-changed",
                    G_CALLBACK (on_scrolled), res);
  res->theme_handler = g_signal_connect (vibeos_theme_get_default (), "changed", G_CALLBACK (on_theme_changed), res);
  g_object_set_data_full (G_OBJECT (res->scroll), "load-res", res, res_free);
  return res->scroll;
}

void
load_resources_set_columns (GtkWidget *page, int columns)
{
  Res *res = g_object_get_data (G_OBJECT (page), "load-res");

  columns = columns >= 2 ? 2 : 1;
  if (columns == res->columns)
    return;
  res->columns = columns;
  place_cards (res);
}

static void
set_entry (Entry *entry, const char *value, const char *extra, const char *extra_value)
{
  set_text (entry->value, value);
  set_text (entry->extra, extra);
  set_text (entry->extra_value, extra_value);
  if (entry->extra_value)
    gtk_widget_set_visible (entry->extra_value, extra_value && *extra_value);
}

/* "2.1 GB (54.0%) of 3.8 GB", as GNOME's legend */
static char *
used_of (guint64 used, guint64 total)
{
  g_autofree char *u = load_format_size (used), *t = load_format_size (total);

  /* TRANSLATORS: memory or swap in use: the amount, its percentage of the whole, and the whole */
  return g_strdup_printf (_("%s (%.1f%%) of %s"), u, total ? 100.0 * used / total : 0.0, t);
}

void
load_resources_push (GtkWidget *page, const LoadSample *sample)
{
  Res *res = g_object_get_data (G_OBJECT (page), "load-res");
  g_autofree double *cpu = g_new (double, res->n_cpus + 1);
  double two[2];
  g_autofree char *total = load_format_percent (sample->cpu_total);
  guint n_clusters;

  /* the CPU */
  for (int i = 0; i < res->n_cpus; i++)
    {
      g_autofree char *text = load_format_percent (sample->cpu[i]);

      cpu[i] = sample->cpu[i];
      set_text (res->cores[i]->value, text);
    }
  cpu[res->n_cpus] = sample->cpu_total;
  load_graph_push (res->graphs[0], cpu);
  set_text (res->total->value, total);
  set_text (res->cpu_value, total);
  load_sampler_clusters (res->sampler, &n_clusters);
  for (guint c = 0; c < n_clusters; c++)
    if (res->cluster_labels[c])
      {
        g_autoptr(GString) text = g_string_new (NULL);

        cluster_text (res, c, text);
        set_text (res->cluster_labels[c], text->str);
      }

  /* memory and swap */
  {
    g_autofree char *mem = used_of (sample->mem_used, sample->mem_total);
    g_autofree char *cache_size = load_format_size (sample->mem_cache);
    /* TRANSLATORS: the page cache's size, under the memory in use */
    g_autofree char *cache = g_strdup_printf (_("Cache %s"), cache_size);
    g_autofree char *swap = sample->swap_total ? used_of (sample->swap_used, sample->swap_total)
                                               : g_strdup (_("not available"));
    g_autofree char *zram = NULL;

    if (sample->zram && sample->zram_stored)
      {
        g_autofree char *stored = load_format_size (sample->zram_stored);
        g_autofree char *memory = load_format_size (sample->zram_memory);

        /* TRANSLATORS: swap kept in memory, compressed (zram): what it holds, and the memory that takes */
        zram = g_strdup_printf (_("zram: %s compressed into %s"), stored, memory);
      }
    else if (sample->zram)
      /* TRANSLATORS: swap kept in memory, compressed (zram), with nothing in it yet */
      zram = g_strdup (_("zram: empty"));
    two[0] = sample->mem_total ? 100.0 * sample->mem_used / sample->mem_total : NAN;
    two[1] = sample->swap_total ? 100.0 * sample->swap_used / sample->swap_total : NAN;
    load_graph_push (res->graphs[1], two);
    set_entry (res->mem, mem, cache, NULL);
    set_entry (res->swap, swap, zram, NULL);
    gtk_widget_set_visible (gtk_widget_get_parent (res->swap->extra), zram != NULL);
  }

  /* the network and the disks: the rates, and the totals since the system started */
  {
    g_autofree char *rx = load_format_rate (sample->net_rx_rate), *tx = load_format_rate (sample->net_tx_rate);
    g_autofree char *rd = load_format_rate (sample->disk_read_rate), *wr = load_format_rate (sample->disk_write_rate);
    g_autofree char *rxt = load_format_size (sample->net_rx_total), *txt = load_format_size (sample->net_tx_total);
    g_autofree char *rdt = load_format_size (sample->disk_read_total);
    g_autofree char *wrt = load_format_size (sample->disk_write_total);

    two[0] = sample->net_rx_rate;
    two[1] = sample->net_tx_rate;
    load_graph_push (res->graphs[2], two);
    two[0] = sample->disk_read_rate;
    two[1] = sample->disk_write_rate;
    load_graph_push (res->graphs[3], two);
    set_entry (res->rx, rx, _("Total received"), rxt);
    set_entry (res->tx, tx, _("Total sent"), txt);
    set_entry (res->rd, rd, _("Total read"), rdt);
    set_entry (res->wr, wr, _("Total written"), wrt);
  }
}

void
load_resources_gap (GtkWidget *page, int seconds)
{
  Res *res = g_object_get_data (G_OBJECT (page), "load-res");

  for (int i = 0; i < 4; i++)
    load_graph_gap (res->graphs[i], seconds);
}
