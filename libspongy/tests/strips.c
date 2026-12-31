/* A page shown from its strips is the page as GTK draws it: the pixels of both, at many
 * places of it, but for the rounding of a shadow drawn twice into 8 bits. Skipped (77)
 * without a display. */
#include "../spongy-gtk.c"

#define W 360
#define H 700

static guchar *
pixels (GtkWidget *view, GskRenderer *renderer, int scale, bool from_strips)
{
  SpongyScrollView *self = SPONGY_SCROLL_VIEW (view);
  GtkSnapshot *snapshot = NULL;
  /* twice for the page to count as unchanged, then a frame for each strip that is still missing */
  for (int i = 0; i < (from_strips ? 3 + N_STRIPS : 1); i++) {
    if (snapshot)
      g_object_unref (snapshot);
    self->tick = from_strips;
    snapshot = gtk_snapshot_new ();
    gtk_snapshot_scale (snapshot, scale, scale);
    gtk_snapshot_append_color (snapshot, &(GdkRGBA) { .9, .92, 1, 1 }, &GRAPHENE_RECT_INIT (0, 0, W, H));
    GTK_WIDGET_GET_CLASS (view)->snapshot (view, snapshot);
    self->tick = 0;
    if (self->strips.draw_idle) {
      g_source_remove (self->strips.draw_idle);
      strip_draw (self);
    }
  }
  GskRenderNode *node = gtk_snapshot_free_to_node (snapshot);
  GdkTexture *texture = gsk_renderer_render_texture (renderer, node, &GRAPHENE_RECT_INIT (0, 0, W * scale, H * scale));
  guchar *data = g_malloc ((gsize) W * scale * H * scale * 4);
  gdk_texture_download (texture, data, W * scale * 4);
  g_object_unref (texture);
  gsk_render_node_unref (node);
  return data;
}

int
main (int argc, char **argv)
{
  if (!gtk_init_check ())
    return 77;
  GtkWidget *window = gtk_window_new (), *view = spongy_scroll_view_new (), *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 3);
  GtkCssProvider *css = gtk_css_provider_new ();
  gtk_css_provider_load_from_string (css, ".row { background: linear-gradient(90deg, #fff, #cde); border-radius: 14px;"
                                          "  border: 1px solid #357; padding: 9px; box-shadow: 0 1px 4px rgba(0,0,0,.5); }");
  gtk_style_context_add_provider_for_display (gdk_display_get_default (), GTK_STYLE_PROVIDER (css), 900);
  for (int i = 0; i < 70; i++) {
    char *text = g_strdup_printf ("Row %d: Zażółć gęślą jaźń, %d %%", i, i * 7 % 100);
    GtkWidget *label = gtk_label_new (text);
    g_free (text);
    if (i % 3)
      gtk_widget_add_css_class (label, "row");
    gtk_box_append (GTK_BOX (box), label);
  }
  spongy_scroll_view_set_child (SPONGY_SCROLL_VIEW (view), box);
  gtk_window_set_default_size (GTK_WINDOW (window), W, H);
  gtk_window_set_decorated (GTK_WINDOW (window), FALSE);
  gtk_window_set_child (GTK_WINDOW (window), view);
  gtk_window_present (GTK_WINDOW (window));
  for (gint64 end = g_get_monotonic_time () + 700000; g_get_monotonic_time () < end;)
    g_main_context_iteration (NULL, FALSE);

  SpongyScrollView *self = SPONGY_SCROLL_VIEW (view);
  GskRenderer *renderer = gtk_native_get_renderer (GTK_NATIVE (window));
  int scale = (int) ceil (device_scale (self)), worst = 0, differ = 0, shown = 0;
  for (int i = 0; i < 60; i++) {
    self->list.offset = i * (self->list.max_offset / 59);
    size_allocate (view, W, H, -1);
    guchar *drawn = pixels (view, renderer, scale, false), *strips = pixels (view, renderer, scale, true);
    shown += self->strips.same >= 2 && self->strips.wanted < 0;
    for (gsize k = 0; k < (gsize) W * scale * H * scale * 4; k++)
      if (drawn[k] != strips[k]) {
        differ++;
        worst = MAX (worst, abs (drawn[k] - strips[k]));
      }
    g_free (drawn);
    g_free (strips);
  }
  g_print ("scale %d, %d of 60 places from the strips; %d values differ, by up to %d of 255\n", scale, shown, differ, worst);
  gtk_window_destroy (GTK_WINDOW (window));
  return worst <= 3 && shown >= 50 ? 0 : 1;
}
