/* An app whose desktop is gone ends.
 *
 * GDK ends an app that has lost its display ("Lost connection to Wayland compositor"), but only from the main loop. An
 * app that was drawing at that moment never gets back there: GTK 4.24's Vulkan renderer tries the lost surface again
 * and again (VK_ERROR_SURFACE_LOST_KHR). After a restart of the desktop such an app stayed as a process nobody could
 * see, at 100 % of a processor core and writing to the journal, until the phone was restarted.
 *
 * A thread of its own waits for the end of the connection, asleep until then, and ends the app if GDK has not. */
#include <errno.h>
#include <gdk/wayland/gdkwayland.h>
#include <gtk/gtk.h>
#include <poll.h>
#include <unistd.h>
#include <wayland-client-core.h>

/* what GDK has to end the app itself */
#define GRACE_S 3

G_GNUC_INTERNAL void _vibeos_display_lost_init (void);

static gpointer
wait_for_the_end (gpointer data)
{
  /* no events asked for: poll returns for POLLHUP and POLLERR alone, and never takes a message from GDK */
  struct pollfd connection = { .fd = GPOINTER_TO_INT (data) };
  int n;
  do
    n = poll (&connection, 1, -1);
  while (n == 0 || (n < 0 && errno == EINTR));
  if (n < 0 || !(connection.revents & (POLLHUP | POLLERR)))
    return NULL;
  sleep (GRACE_S);
  static const char gone[] = "libvibeos: the desktop is gone and the app did not end by itself: ended\n";
  if (write (STDERR_FILENO, gone, sizeof gone - 1) < 0) {
    /* nowhere to say it */
  }
  _exit (1);
}

/* vibeos_init_full: the display is open */
void
_vibeos_display_lost_init (void)
{
  GdkDisplay *display = gdk_display_get_default ();
  if (GDK_IS_WAYLAND_DISPLAY (display)) {
    int fd = wl_display_get_fd (gdk_wayland_display_get_wl_display (display));
    g_thread_unref (g_thread_new ("display-lost", wait_for_the_end, GINT_TO_POINTER (fd)));
  }
}
