/* LoadGraph (load-graph.h): GNOME System Monitor's load graph (load-graph.cpp, gsm-graph.c) drawn anew with GTK 4's
 * paths, in the theme's colours.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-graph.h"
#include "load-format.h"

#include <glib/gi18n.h>
#include <math.h>
#include <spongy-gtk.h>
#include <string.h>
#include <vibeos.h>

#define MAX_SERIES   16
#define RADIUS       12.0       /* dp: the plot's corners */
#define LABEL_SP     11.0       /* the axes' text */
#define PAD          6.0        /* dp: the labels' inset */

typedef struct {
  double   v[LOAD_HISTORY];
  double   width;
  GdkRGBA  color;
  gboolean visible;
} Series;

struct _LoadGraph {
  GtkWidget      parent_instance;
  LoadGraphScale scale;
  Series         series[MAX_SERIES];
  int            n;
  gboolean       fill;
  gboolean       dirty;         /* a point came while it was out of sight */
};

G_DEFINE_FINAL_TYPE (LoadGraph, load_graph, GTK_TYPE_WIDGET)

double
load_graph_round_top (double highest)
{
  double base;
  static const double steps[] = { 1, 2, 5, 10 };

  if (!(highest > 1000))
    return 1000;
  base = pow (10, floor (log10 (highest)));
  for (gsize i = 0; i < G_N_ELEMENTS (steps); i++)
    if (steps[i] * base >= highest)
      return steps[i] * base;
  return 10 * base;
}

double
load_graph_get_top (LoadGraph *self)
{
  double highest = 0;

  if (self->scale == LOAD_GRAPH_PERCENT)
    return 100;
  for (int s = 0; s < self->n; s++)
    if (self->series[s].visible)
      for (int i = 0; i < LOAD_HISTORY; i++)
        if (!isnan (self->series[s].v[i]))
          highest = MAX (highest, self->series[s].v[i]);
  return load_graph_round_top (highest);
}

/* ---- drawing -------------------------------------------------------------------------------------------------- */

static PangoLayout *
label_layout (GtkWidget *widget, const char *text)
{
  PangoLayout *layout = gtk_widget_create_pango_layout (widget, text);
  PangoFontDescription *font = pango_font_description_new ();

  pango_font_description_set_family (font, vibeos_font_families ("VibeOS Roboto, Roboto, sans-serif"));
  pango_font_description_set_absolute_size (font, vibeos_sp (LABEL_SP) * PANGO_SCALE);
  pango_layout_set_font_description (layout, font);
  pango_font_description_free (font);
  return layout;
}

/* the text at (x, y), its anchor `ax` across (0 its start, 1 its end) and `ay` down */
static void
draw_label (GtkSnapshot *snapshot, GtkWidget *widget, const char *text, double x, double y, double ax, double ay,
            const GdkRGBA *color)
{
  g_autoptr(PangoLayout) layout = label_layout (widget, text);
  int w, h;

  pango_layout_get_pixel_size (layout, &w, &h);
  gtk_snapshot_save (snapshot);
  gtk_snapshot_translate (snapshot, &GRAPHENE_POINT_INIT (round (x - ax * w), round (y - ay * h)));
  gtk_snapshot_append_layout (snapshot, layout, color);
  gtk_snapshot_restore (snapshot);
}

static double
label_height (GtkWidget *widget)
{
  g_autoptr(PangoLayout) layout = label_layout (widget, "0");
  int h;

  pango_layout_get_pixel_size (layout, NULL, &h);
  return h;
}

static void
load_graph_snapshot (GtkWidget *widget, GtkSnapshot *snapshot)
{
  LoadGraph *self = LOAD_GRAPH (widget);
  double w = gtk_widget_get_width (widget), h = gtk_widget_get_height (widget);
  double axis = label_height (widget) + 4, ph = h - axis, top = load_graph_get_top (self);
  GdkRGBA plot = vibeos_color_alpha (VIBEOS_SURFACE_CONTAINER_LOWEST, 0.55);
  GdkRGBA grid = vibeos_color_alpha (VIBEOS_OUTLINE_VARIANT, 0.8);
  GdkRGBA text = vibeos_color (VIBEOS_ON_SURFACE_VARIANT);
  GskRoundedRect shape;
  g_autofree char *top_text = NULL, *mid_text = NULL, *left = NULL;

  self->dirty = FALSE;
  if (w < 20 || ph < 20)
    return;

  /* the plot, its grid: a line at each quarter of the scale, a column for every 10 seconds */
  gsk_rounded_rect_init_from_rect (&shape, &GRAPHENE_RECT_INIT (0, 0, w, ph), RADIUS);
  gtk_snapshot_push_rounded_clip (snapshot, &shape);
  gtk_snapshot_append_color (snapshot, &plot, &GRAPHENE_RECT_INIT (0, 0, w, ph));
  for (int i = 1; i < 4; i++)
    gtk_snapshot_append_color (snapshot, &grid, &GRAPHENE_RECT_INIT (0, round (ph * i / 4.0), w, 1));
  for (int i = 1; i < 6; i++)
    gtk_snapshot_append_color (snapshot, &grid, &GRAPHENE_RECT_INIT (round (w * i / 6.0), 0, 1, ph));

  /* the series, the oldest point at the left */
  for (int s = 0; s < self->n; s++)
    {
      Series *series = &self->series[s];
      g_autoptr(GskPathBuilder) line = NULL, area = NULL;
      g_autoptr(GskPath) line_path = NULL, area_path = NULL;
      g_autoptr(GskStroke) stroke = NULL;
      gboolean open = FALSE;
      double first_x = 0, last_x = 0;
      int points = 0;

      if (!series->visible)
        continue;
      line = gsk_path_builder_new ();
      area = gsk_path_builder_new ();
      for (int i = 0; i < LOAD_HISTORY; i++)
        {
          double v = series->v[i], x, y;

          if (isnan (v))
            {
              if (open && self->fill)
                {
                  gsk_path_builder_line_to (area, last_x, ph);
                  gsk_path_builder_line_to (area, first_x, ph);
                  gsk_path_builder_close (area);
                }
              open = FALSE;
              continue;
            }
          x = w * i / (LOAD_HISTORY - 1);
          y = ph - CLAMP (v / top, 0, 1) * (ph - series->width) - series->width / 2;
          if (!open)
            {
              gsk_path_builder_move_to (line, x, y);
              if (self->fill)
                {
                  gsk_path_builder_move_to (area, x, ph);
                  gsk_path_builder_line_to (area, x, y);
                }
              first_x = x;
              open = TRUE;
            }
          else
            {
              gsk_path_builder_line_to (line, x, y);
              if (self->fill)
                gsk_path_builder_line_to (area, x, y);
            }
          last_x = x;
          points++;
        }
      if (open && self->fill)
        {
          gsk_path_builder_line_to (area, last_x, ph);
          gsk_path_builder_line_to (area, first_x, ph);
          gsk_path_builder_close (area);
        }
      if (points == 0)
        continue;
      if (self->fill)
        {
          GdkRGBA under = series->color;

          under.alpha *= 0.14f;
          area_path = gsk_path_builder_to_path (area);
          gtk_snapshot_append_fill (snapshot, area_path, GSK_FILL_RULE_WINDING, &under);
        }
      line_path = gsk_path_builder_to_path (line);
      stroke = gsk_stroke_new (series->width);
      gsk_stroke_set_line_join (stroke, GSK_LINE_JOIN_ROUND);
      gsk_stroke_set_line_cap (stroke, GSK_LINE_CAP_ROUND);
      gtk_snapshot_append_stroke (snapshot, line_path, stroke, &series->color);
    }
  gtk_snapshot_pop (snapshot);

  /* the scale at the top and the middle, inside the plot; the time under it */
  if (self->scale == LOAD_GRAPH_PERCENT)
    {
      /* TRANSLATORS: the percentage graphs' scale, "100 %" */
      top_text = g_strdup_printf (_("%.0f %%"), 100.0);
      mid_text = g_strdup_printf (_("%.0f %%"), 50.0);
    }
  else
    {
      top_text = load_format_rate (top);
      mid_text = load_format_rate (top / 2);
    }
  draw_label (snapshot, widget, top_text, PAD, PAD - 2, 0, 0, &text);
  draw_label (snapshot, widget, mid_text, PAD, round (ph / 2) + 2, 0, 0, &text);
  /* TRANSLATORS: the graphs' time axis, at its left end: the graph shows the last 60 seconds */
  left = g_strdup_printf (ngettext ("%u sec", "%u secs", LOAD_HISTORY - 1), LOAD_HISTORY - 1);
  draw_label (snapshot, widget, left, 2, h, 0, 1, &text);
  draw_label (snapshot, widget, "0", w - 2, h, 1, 1, &text);
}

static void
load_graph_measure (GtkWidget *widget, GtkOrientation orientation, int for_size, int *minimum, int *natural,
                    int *minimum_baseline, int *natural_baseline)
{
  /* any width; a plot of 120 dp and the time axis under it */
  if (orientation == GTK_ORIENTATION_HORIZONTAL)
    *minimum = *natural = 120;
  else
    *minimum = *natural = 120 + (int) ceil (label_height (widget)) + 4;
}

static gboolean
on_screen (LoadGraph *self)
{
  GtkWidget *widget = GTK_WIDGET (self), *view;
  graphene_rect_t bounds;

  if (!gtk_widget_get_mapped (widget) || !gtk_widget_get_child_visible (widget))
    return FALSE;
  view = gtk_widget_get_ancestor (widget, SPONGY_TYPE_SCROLL_VIEW);
  if (!view)
    return TRUE;
  if (!gtk_widget_compute_bounds (widget, view, &bounds))
    return TRUE;
  return bounds.origin.y + bounds.size.height > 0 && bounds.origin.y < gtk_widget_get_height (view);
}

static void
changed (LoadGraph *self)
{
  if (on_screen (self))
    gtk_widget_queue_draw (GTK_WIDGET (self));
  else
    self->dirty = TRUE;
}

void
load_graph_check_view (LoadGraph *self)
{
  if (self->dirty && on_screen (self))
    {
      self->dirty = FALSE;
      gtk_widget_queue_draw (GTK_WIDGET (self));
    }
}

static void
load_graph_map (GtkWidget *widget)
{
  GTK_WIDGET_CLASS (load_graph_parent_class)->map (widget);
  /* (GTK draws a widget that maps anew) */
  LOAD_GRAPH (widget)->dirty = FALSE;
}

static void
load_graph_class_init (LoadGraphClass *klass)
{
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

  widget_class->snapshot = load_graph_snapshot;
  widget_class->measure = load_graph_measure;
  widget_class->map = load_graph_map;
  gtk_widget_class_set_css_name (widget_class, "load-graph");
  gtk_widget_class_set_accessible_role (widget_class, GTK_ACCESSIBLE_ROLE_IMG);
}

static void
load_graph_init (LoadGraph *self)
{
  gtk_widget_set_hexpand (GTK_WIDGET (self), TRUE);
}

GtkWidget *
load_graph_new (LoadGraphScale scale)
{
  LoadGraph *self = g_object_new (LOAD_TYPE_GRAPH, NULL);

  self->scale = scale;
  return GTK_WIDGET (self);
}

int
load_graph_add_series (LoadGraph *self, double width)
{
  Series *series;

  g_return_val_if_fail (self->n < MAX_SERIES, 0);
  series = &self->series[self->n];
  for (int i = 0; i < LOAD_HISTORY; i++)
    series->v[i] = NAN;
  series->width = width;
  series->visible = TRUE;
  series->color = vibeos_color (VIBEOS_PRIMARY);
  return self->n++;
}

void
load_graph_set_color (LoadGraph *self, int series, const GdkRGBA *color)
{
  g_return_if_fail (series >= 0 && series < self->n);
  self->series[series].color = *color;
  changed (self);
}

void
load_graph_set_visible (LoadGraph *self, int series, gboolean visible)
{
  g_return_if_fail (series >= 0 && series < self->n);
  self->series[series].visible = visible;
  changed (self);
}

gboolean
load_graph_get_visible (LoadGraph *self, int series)
{
  g_return_val_if_fail (series >= 0 && series < self->n, FALSE);
  return self->series[series].visible;
}

void
load_graph_set_fill (LoadGraph *self, gboolean fill)
{
  self->fill = fill;
  changed (self);
}

void
load_graph_push (LoadGraph *self, const double *values)
{
  for (int s = 0; s < self->n; s++)
    {
      memmove (self->series[s].v, self->series[s].v + 1, (LOAD_HISTORY - 1) * sizeof (double));
      self->series[s].v[LOAD_HISTORY - 1] = values[s];
    }
  changed (self);
}

void
load_graph_gap (LoadGraph *self, int seconds)
{
  double none[MAX_SERIES];

  for (int s = 0; s < MAX_SERIES; s++)
    none[s] = NAN;
  for (int i = 0; i < MIN (seconds, LOAD_HISTORY); i++)
    load_graph_push (self, none);
}
