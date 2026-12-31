/* scenes OUT: scenes through GSK's renderer, their pixels to OUT, to compare two sets of its programs */
#include <gtk/gtk.h>
#include <stdlib.h>
static GdkTexture *noise (int w, int h, gboolean a) { gsize n = (gsize) w * h * 4; guchar *b = g_malloc (n); guint32 x = 7; for (gsize i = 0; i < n; i++) { x = x * 1103515245 + 12345; b[i] = (x >> 16) & 255; } if (a) for (gsize i = 0; i < n; i += 4) for (int c = 0; c < 3; c++) b[i + c] = b[i + c] * b[i + 3] / 255; GBytes *y = g_bytes_new_take (b, n); GdkTexture *t = gdk_memory_texture_new (w, h, a ? GDK_MEMORY_R8G8B8A8_PREMULTIPLIED : GDK_MEMORY_R8G8B8X8, y, w * 4); g_bytes_unref (y); return t; }
static void things (GtkSnapshot *s, GdkTexture *t, GdkTexture *u, PangoLayout *l, float o)
{
  GskColorStop st[2] = { { 0, { 1, 0, 0, 1 } }, { 1, { 0, 0, 1, .4 } } }; GskRoundedRect r;
  gtk_snapshot_append_color (s, &(GdkRGBA) { .2, .5, .3, .7 }, &GRAPHENE_RECT_INIT (10 + o, 10 + o, 60, 40));
  gtk_snapshot_append_texture (s, t, &GRAPHENE_RECT_INIT (80 + o, 10 + o, 64, 64)); gtk_snapshot_append_texture (s, u, &GRAPHENE_RECT_INIT (150 + o, 10, 50.5, 64 + o));
  gtk_snapshot_append_linear_gradient (s, &GRAPHENE_RECT_INIT (10 + o, 80, 90, 30 + o), &GRAPHENE_POINT_INIT (10, 80), &GRAPHENE_POINT_INIT (100, 110), st, 2);
  gtk_snapshot_append_radial_gradient (s, &GRAPHENE_RECT_INIT (110 + o, 80 + o, 70, 40), &GRAPHENE_POINT_INIT (145, 100), 30, 30, 0, 1, st, 2);
  gtk_snapshot_push_clip (s, &GRAPHENE_RECT_INIT (20 + o, 130 + o, 70, 30)); gtk_snapshot_append_texture (s, t, &GRAPHENE_RECT_INIT (10, 120, 90, 60)); gtk_snapshot_pop (s);
  gsk_rounded_rect_init_from_rect (&r, &GRAPHENE_RECT_INIT (110 + o, 130, 80, 50), 12); gtk_snapshot_push_rounded_clip (s, &r); gtk_snapshot_append_color (s, &(GdkRGBA) { .9, .6, .1, 1 }, &GRAPHENE_RECT_INIT (100, 120, 100, 80)); gtk_snapshot_append_texture (s, u, &GRAPHENE_RECT_INIT (120 + o, 140, 40, 90)); gtk_snapshot_pop (s);
  gtk_snapshot_save (s); gtk_snapshot_translate (s, &GRAPHENE_POINT_INIT (10 + o, 190 + o)); gtk_snapshot_append_layout (s, l, &(GdkRGBA) { 0, 0, 0, .8 }); gtk_snapshot_restore (s);
  gtk_snapshot_push_opacity (s, .5); gtk_snapshot_append_color (s, &(GdkRGBA) { 0, .1, .9, 1 }, &GRAPHENE_RECT_INIT (150 + o, 190, 30, 30)); gtk_snapshot_append_texture (s, t, &GRAPHENE_RECT_INIT (160, 200 + o, 40, 30)); gtk_snapshot_pop (s);
}
int main (int argc, char **argv)
{
  gtk_init (); GtkWidget *w = gtk_window_new (); gtk_widget_realize (w); GskRenderer *g = gtk_native_get_renderer (GTK_NATIVE (w)); FILE *out = fopen (argv[1], "wb"); GdkTexture *t = noise (64, 64, TRUE), *u = noise (37, 51, FALSE);
  PangoLayout *l = gtk_widget_create_pango_layout (w, "Same pixels? Żółć 123"); double sc[] = { 1, 3, 1.25, .5, .07 }; float of[] = { 0, .5, 1 / 3.f };
  for (int turn = 0; turn < 6; turn++) for (int a = 0; a < 5; a++) for (int b = 0; b < 3; b++) {
    GtkSnapshot *s = gtk_snapshot_new (); gtk_snapshot_append_color (s, &(GdkRGBA) { 1, 1, 1, 1 }, &GRAPHENE_RECT_INIT (0, 0, 900, 900)); gtk_snapshot_scale (s, sc[a], sc[a]);
    if (turn == 1) gtk_snapshot_rotate (s, 17); if (turn == 2) { gtk_snapshot_translate (s, &GRAPHENE_POINT_INIT (230, 0)); gtk_snapshot_rotate (s, 90); } if (turn == 3) { gtk_snapshot_translate (s, &GRAPHENE_POINT_INIT (220, 0)); gtk_snapshot_scale (s, -1, 1); }
    if (turn == 4) { graphene_vec3_t v; graphene_vec3_init (&v, 1, 0, 0); gtk_snapshot_rotate_3d (s, 40, &v); } if (turn == 5) { graphene_vec3_t v; graphene_vec3_init (&v, 0, 1, 0); gtk_snapshot_perspective (s, 400); gtk_snapshot_rotate_3d (s, 30, &v); }
    things (s, t, u, l, of[b]); GskRenderNode *n = gtk_snapshot_free_to_node (s); GdkTexture *x = gsk_renderer_render_texture (g, n, &GRAPHENE_RECT_INIT (0, 0, 700, 700)); static guchar p[700 * 700 * 4]; gdk_texture_download (x, p, 2800); fwrite (p, 1, sizeof p, out); g_object_unref (x); gsk_render_node_unref (n);
  }
  fclose (out); g_print ("%s\n", G_OBJECT_TYPE_NAME (g)); return 0;
}
