/* Text as the Dialer's views draw it: two families, in sizes that follow Font size and weights that follow Bold
 * text (vibeos-text.h), in line boxes with font padding.
 *
 * A line here is as tall as the font's bounding box, not its ascent and descent, so
 * text sits lower in its box than a GtkLabel puts it. The lists measure against these boxes; these helpers
 * give a layout and say where its box is. */
#pragma once

#include <gtk/gtk.h>
#include <vibeos.h>

G_BEGIN_DECLS

typedef enum {
  TEXT_GSF,                     /* the Dialer's own text */
  TEXT_ROBOTO,                  /* text in the system's styles: menus, dialogs, settings rows */
} TextFamily;

typedef struct {
  TextFamily family;
  double size;                  /* sp: px at a font size of 1 */
  int weight;                   /* as drawn with Bold text on: 700 for a 400, 800 for a 500 */
} TextStyle;

/* the Dialer's text styles */
#define TEXT_PRIMARY      ((TextStyle) { TEXT_GSF, 16, 700 })     /* a row's main line */
#define TEXT_SECONDARY    ((TextStyle) { TEXT_GSF, 14, 700 })     /* a row's second line */
#define TEXT_OVERLINE     ((TextStyle) { TEXT_GSF, 14, 800 })     /* a section header */

/* text and icon colours: the theme's roles */
#define COLOR_TEXT_PRIMARY    VIBEOS_ON_SURFACE
#define COLOR_TEXT_SECONDARY  VIBEOS_ON_SURFACE_VARIANT
#define COLOR_ICON            VIBEOS_ON_SURFACE
#define COLOR_ACCENT_TEXT     VIBEOS_PRIMARY

/* the theme's colour for a role, as it is now: read it as you draw */
GdkRGBA      text_rgb (VibeosColor color);
/* the px of the style's text at the font size in effect */
double       text_px (TextStyle style);

/* a single-line layout in @style; @width > 0 ellipsizes it at the end to that width */
PangoLayout *text_layout (GtkWidget *widget, TextStyle style, const char *text, double width);
void         text_layout_set_style (PangoLayout *layout, TextStyle style);
/* the height of the layout's lines in that box */
double       text_box_height (PangoLayout *layout, TextStyle style);
/* the layout's line width (its logical width; a wrapped layout's widest line) */
double       text_width (PangoLayout *layout);
/* draws @layout with its box's top-left at (x, box_top) */
void         text_draw (GtkSnapshot *snapshot, PangoLayout *layout, TextStyle style, double x, double box_top,
                        const GdkRGBA *color);

/* Right to left (Hebrew, Arabic: @widget's direction, the UI's): the views lay their parts out from the start, the
 * left or the right, as a GtkBox would, so a row's picture is at the right and its text right of the buttons */
gboolean     text_rtl (GtkWidget *widget);
/* the left of a part @width wide whose start is @x from the start of an area @frame wide (its left is 0): @x, or in a
 * right-to-left UI frame - x - width */
double       text_mirror (GtkWidget *widget, double frame, double x, double width);
/* text_draw with the text's start @x from the start of an area @frame wide: its left edge at @x, or in a
 * right-to-left UI its right edge frame - x from the left; every line at that start of the layout's width, whatever
 * its own direction (a Hebrew name in English, a Latin one in Hebrew) */
void         text_draw_start (GtkSnapshot *snapshot, GtkWidget *widget, double frame, PangoLayout *layout,
                              TextStyle style, double x, double box_top, const GdkRGBA *color);

G_END_DECLS
