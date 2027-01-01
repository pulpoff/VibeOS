/* An app that is hidden gives its windows' buffers back.
 *
 * GTK keeps a window's swapchain for as long as the window is there: three or four pictures of the whole window, 28 MB
 * of graphics memory for each app in the background of a Galaxy S10e, which nobody sees. The desktop has the last one
 * as its own, for the overview's card and for the moment the app comes back.
 *
 * GTK marks a window "suspended" about three seconds after the desktop stopped showing it. GIVE_BACK_S later its
 * renderer is unrealized, which drops the swapchain and leaves the window, its surface and what the app has loaded as
 * they are. It is realized again as the window is shown, before anything is drawn while it is hidden, or as the app asks
 * for the renderer (vibeos_widget_get_renderer). After the last two the buffers go again, twice as long after as the time
 * before: a picture that loads late costs them once, and an app that goes on drawing does not make its buffers anew
 * every few seconds. No timer runs in an app that is shown, nor in one that is
 * hidden and draws nothing.
 *
 * Only GTK itself can attach a renderer to a surface beforehand, so GDK does it at the first drawing after that and says
 * so: one "has not been set up for rendering. Attaching ..." in the log for each time an app comes back. */
#include "vibeos-style.h"

/* an app left for a moment and come back to keeps its buffers */
#define GIVE_BACK_S 3
#define GIVE_BACK_MOST_S 192

typedef struct {
  GtkWindow     *window;
  GdkFrameClock *clock;  /* while given back: the one watched for a drawing */
  gulong         drawing;
  guint          timer;
  guint          wait_s; /* from what is drawn while hidden to giving back again */
} Hidden;

G_GNUC_INTERNAL void _vibeos_hidden_init (void);

static GQuark
hidden_quark (void)
{
  static GQuark quark;

  if (!quark)
    quark = g_quark_from_static_string ("vibeos-hidden");
  return quark;
}

static gboolean give_back (gpointer data);

static void
take_again (Hidden *hidden)
{
  GtkNative *native = GTK_NATIVE (hidden->window);
  GskRenderer *renderer = gtk_native_get_renderer (native);
  GdkSurface *surface = gtk_native_get_surface (native);
  g_autoptr (GError) error = NULL;

  if (!hidden->clock)
    return;
  g_clear_signal_handler (&hidden->drawing, hidden->clock);
  g_clear_object (&hidden->clock);
  /* a window closed meanwhile has neither, and gets new ones if it is shown again */
  if (renderer && surface && !gsk_renderer_is_realized (renderer) && !gsk_renderer_realize (renderer, surface, &error))
    g_warning ("a window's renderer does not come back: %s", error->message);
}

/* needed while hidden: there again, for a while */
static void
borrow (Hidden *hidden)
{
  take_again (hidden);
  g_clear_handle_id (&hidden->timer, g_source_remove);
  hidden->wait_s = MIN (hidden->wait_s * 2, GIVE_BACK_MOST_S);
  hidden->timer = g_timeout_add_seconds (hidden->wait_s, give_back, hidden);
}

static void
on_drawing (GdkFrameClock *clock, Hidden *hidden)
{
  borrow (hidden);
}

static gboolean
give_back (gpointer data)
{
  Hidden *hidden = data;
  GskRenderer *renderer = gtk_native_get_renderer (GTK_NATIVE (hidden->window));
  GdkFrameClock *clock = gtk_widget_get_frame_clock (GTK_WIDGET (hidden->window));

  hidden->timer = 0;
  if (hidden->clock || !gtk_window_is_suspended (hidden->window) || !clock || !renderer || !gsk_renderer_is_realized (renderer))
    return G_SOURCE_REMOVE;
  gsk_renderer_unrealize (renderer);
  /* something in the window changes while it is hidden: GTK draws it then, and needs the renderer */
  hidden->clock = g_object_ref (clock);
  hidden->drawing = g_signal_connect (clock, "before-paint", G_CALLBACK (on_drawing), hidden);
  return G_SOURCE_REMOVE;
}

static void
on_suspended (GtkWindow *window, GParamSpec *pspec, Hidden *hidden)
{
  g_clear_handle_id (&hidden->timer, g_source_remove);
  if (gtk_window_is_suspended (window)) {
    hidden->wait_s = GIVE_BACK_S;
    hidden->timer = g_timeout_add_seconds (hidden->wait_s, give_back, hidden);
  } else if (hidden->clock) {
    take_again (hidden);
    /* the buffers are made with the first drawing: now, not at the first touch */
    gtk_widget_queue_draw (GTK_WIDGET (window));
  }
}

static void
hidden_free (gpointer data)
{
  Hidden *hidden = data;

  g_clear_handle_id (&hidden->timer, g_source_remove);
  if (hidden->clock)
    g_clear_signal_handler (&hidden->drawing, hidden->clock);
  g_clear_object (&hidden->clock);
  g_free (hidden);
}

static void
on_windows (GListModel *windows, guint position, guint removed, guint added, gpointer data)
{
  for (guint i = position; i < position + added; i++) {
    g_autoptr (GtkWindow) window = g_list_model_get_item (windows, i);
    Hidden *hidden;

    if (g_object_get_qdata (G_OBJECT (window), hidden_quark ()))
      continue;
    hidden = g_new0 (Hidden, 1);
    hidden->window = window;
    g_object_set_qdata_full (G_OBJECT (window), hidden_quark (), hidden, hidden_free);
    g_signal_connect (window, "notify::suspended", G_CALLBACK (on_suspended), hidden);
  }
}

/* vibeos_init_full: the display is open */
void
_vibeos_hidden_init (void)
{
  GListModel *windows = gtk_window_get_toplevels ();

  g_signal_connect (windows, "items-changed", G_CALLBACK (on_windows), NULL);
  on_windows (windows, 0, 0, g_list_model_get_n_items (windows), NULL);
}

GskRenderer *
vibeos_widget_get_renderer (GtkWidget *widget)
{
  GtkNative *native = gtk_widget_get_native (widget);
  Hidden *hidden = native ? g_object_get_qdata (G_OBJECT (native), hidden_quark ()) : NULL;

  if (hidden && hidden->clock)
    borrow (hidden);
  return native ? gtk_native_get_renderer (native) : NULL;
}
