/* A window the desktop stops showing gives its buffers back and has them again when they are needed (vibeos-hidden.c).
 * On a display (test-live-theme.sh); the display never hides a window, so whether it does is this test's own word. */
#include <gtk/gtk.h>

static gboolean suspended;

static gboolean
stand_in_is_suspended (GtkWindow *window)
{
  return suspended;
}

#define gtk_window_is_suspended stand_in_is_suspended
#include "../vibeos-hidden.c"

/* GDK tells of the first drawing after the buffers came back (vibeos-hidden.c), and of a graphics driver that does not
 * suit; any other warning ends the test */
static GLogWriterOutput
write_log (GLogLevelFlags level, const GLogField *fields, gsize n, gpointer data)
{
  for (gsize i = 0; i < n; i++)
    if (g_str_equal (fields[i].key, "MESSAGE")
        && (strstr (fields[i].value, "has not been set up for rendering") || g_str_has_prefix (fields[i].value, "Vulkan: ")))
      return G_LOG_WRITER_HANDLED;
  return g_log_writer_default (level, fields, n, data);
}

static void
wait_ms (guint ms)
{
  gint64 end = g_get_monotonic_time () + ms * G_GINT64_CONSTANT (1000);

  while (g_get_monotonic_time () < end)
    if (!g_main_context_iteration (NULL, FALSE))
      g_usleep (2000);
}

static void
set_hidden (GtkWidget *window, gboolean hidden)
{
  suspended = hidden;
  g_object_notify (G_OBJECT (window), "suspended");
}

static gboolean
ready (GtkWidget *window)
{
  GskRenderer *renderer = gtk_native_get_renderer (GTK_NATIVE (window));

  return renderer && gsk_renderer_is_realized (renderer);
}

int
main (int argc, char **argv)
{
  g_log_set_writer_func (write_log, NULL, NULL);
  gtk_test_init (&argc, &argv);
  _vibeos_hidden_init ();
  GtkWidget *window = gtk_window_new (), *label = gtk_label_new ("one");
  gtk_window_set_child (GTK_WINDOW (window), label);
  gtk_window_present (GTK_WINDOW (window));
  wait_ms (500);
  g_assert_true (ready (window));

  /* left for a moment only: nothing is given back */
  set_hidden (window, TRUE);
  wait_ms (1000);
  set_hidden (window, FALSE);
  wait_ms (GIVE_BACK_S * 1000 + 500);
  g_assert_true (ready (window));

  /* hidden for longer, then shown: ready at once */
  set_hidden (window, TRUE);
  wait_ms (GIVE_BACK_S * 1000 + 1500);
  g_assert_false (ready (window));
  set_hidden (window, FALSE);
  g_assert_true (ready (window));
  wait_ms (200);

  /* the app draws with it while hidden: ready as it asks, and given back again */
  set_hidden (window, TRUE);
  wait_ms (GIVE_BACK_S * 1000 + 1500);
  g_assert_false (ready (window));
  GtkSnapshot *snapshot = gtk_snapshot_new ();
  gtk_snapshot_append_color (snapshot, &(GdkRGBA) { 1, 0, 0, 1 }, &GRAPHENE_RECT_INIT (0, 0, 8, 8));
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  g_autoptr (GdkTexture) texture = gsk_renderer_render_texture (vibeos_widget_get_renderer (label), node,
                                                                &GRAPHENE_RECT_INIT (0, 0, 8, 8));
  g_assert_nonnull (texture);
  g_assert_true (ready (window));
  wait_ms (GIVE_BACK_S * 2 * 1000 + 1500);
  g_assert_false (ready (window));

  /* something in it changes while it is hidden: the renderer is there for it, and given back later still */
  gtk_label_set_text (GTK_LABEL (label), "two");
  gdk_frame_clock_request_phase (gtk_widget_get_frame_clock (window), GDK_FRAME_CLOCK_PHASE_BEFORE_PAINT);
  wait_ms (500);
  g_assert_true (ready (window));
  wait_ms (GIVE_BACK_S * 2 * 1000 + 1500);
  g_assert_true (ready (window));
  wait_ms (GIVE_BACK_S * 2 * 1000);
  g_assert_false (ready (window));

  /* closed while given back */
  set_hidden (window, FALSE);
  set_hidden (window, TRUE);
  wait_ms (GIVE_BACK_S * 1000 + 1500);
  g_assert_false (ready (window));
  gtk_window_destroy (GTK_WINDOW (window));
  wait_ms (200);
  g_assert_cmpuint (g_list_model_get_n_items (gtk_window_get_toplevels ()), ==, 0);
  return 0;
}
