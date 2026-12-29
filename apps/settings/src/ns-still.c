/* A drawing that stays as it is while the page scrolls: see ns-still.h.
 *
 * What a GtkDrawingArea draws reaches the renderer as cairo's commands, and GTK's Vulkan and GL renderers play them
 * into a new image and upload it in every frame the area is seen in, though nothing in it changed: on a POCO X3 NFC
 * Data usage's chart held its page at 66 of 120 frames a second. Here the commands are played once, into a texture,
 * which stays on the GPU. GTK asks for a snapshot only when the widget changed, so nothing has to be compared. */
#include "ns-still.h"

#include <math.h>

#define NS_TYPE_STILL (ns_still_get_type ())
G_DECLARE_FINAL_TYPE (NsStill, ns_still, NS, STILL, GtkDrawingArea)

struct _NsStill {
  GtkDrawingArea         parent_instance;
  GtkDrawingAreaDrawFunc draw;
  gpointer               data;
};

G_DEFINE_FINAL_TYPE (NsStill, ns_still, GTK_TYPE_DRAWING_AREA)

static void
ns_still_snapshot (GtkWidget *widget, GtkSnapshot *snapshot)
{
  NsStill *self = NS_STILL (widget);
  int w = gtk_widget_get_width (widget), h = gtk_widget_get_height (widget);
  GtkNative *native = gtk_widget_get_native (widget);
  GdkSurface *surface = native ? gtk_native_get_surface (native) : NULL;
  double scale = surface ? gdk_surface_get_scale (surface) : gtk_widget_get_scale_factor (widget);
  if (w <= 0 || h <= 0)
    return;

  int pw = (int) ceil (w * scale), ph = (int) ceil (h * scale);
  cairo_surface_t *image = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, pw, ph);
  cairo_surface_set_device_scale (image, scale, scale);
  cairo_t *cr = cairo_create (image);
  self->draw (GTK_DRAWING_AREA (self), cr, w, h, self->data);
  gboolean ok = cairo_status (cr) == CAIRO_STATUS_SUCCESS;
  cairo_destroy (cr);
  cairo_surface_flush (image);
  if (ok) {
    int stride = cairo_image_surface_get_stride (image);
    g_autoptr (GBytes) bytes =
      g_bytes_new_with_free_func (cairo_image_surface_get_data (image), (gsize) stride * ph,
                                  (GDestroyNotify) cairo_surface_destroy, cairo_surface_reference (image));
    g_autoptr (GdkTexture) texture = gdk_memory_texture_new (pw, ph, GDK_MEMORY_DEFAULT, bytes, stride);
    gtk_snapshot_append_texture (snapshot, texture, &GRAPHENE_RECT_INIT (0, 0, pw / scale, ph / scale));
  }
  cairo_surface_destroy (image);
}

static void
ns_still_class_init (NsStillClass *klass)
{
  GTK_WIDGET_CLASS (klass)->snapshot = ns_still_snapshot;
}

static void
ns_still_init (NsStill *self)
{
}

GtkWidget *
ns_still_new (GtkDrawingAreaDrawFunc draw, gpointer data)
{
  NsStill *self = g_object_new (NS_TYPE_STILL, NULL);
  self->draw = draw;
  self->data = data;
  return GTK_WIDGET (self);
}
