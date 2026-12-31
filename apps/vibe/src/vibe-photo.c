/* vibe-photo: see vibe-photo.h. */
#include "vibe-photo.h"

#include <gio/gdesktopappinfo.h>
#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <vibeos.h>

/* A question's picture: what a model on the phone's chip looks at (about 450 pixels a side), and more, for one on a
 * server; and what VibeOS's server takes with a question, 256 kB with the conversation, in base64 */
#define SIDE_MAX  896
#define BYTES_MAX (110 * 1024)

typedef struct {
  GtkWidget *anchor;            /* weak */
  VibePhotoReady ready;
  gpointer data;
  gint64 since;                 /* the Camera was opened then */
  gulong active;
} Ask;

static void
ask_free (Ask *ask)
{
  g_clear_weak_pointer (&ask->anchor);
  g_free (ask);
}

/* ---------------- the picture ---------------- */

GBytes *
vibe_photo_small (const char *path, GError **error)
{
  g_autoptr (GdkPixbuf) full = NULL, upright = NULL, small = NULL;
  int width, height, w, h;
  double scale;

  /* (a photo of 12 megapixels is not needed whole: the loader makes it smaller as it reads) */
  full = gdk_pixbuf_new_from_file_at_scale (path, SIDE_MAX, SIDE_MAX, TRUE, error);
  if (!full)
    return NULL;
  /* as the camera was held */
  upright = gdk_pixbuf_apply_embedded_orientation (full);
  width = gdk_pixbuf_get_width (upright);
  height = gdk_pixbuf_get_height (upright);
  scale = MIN (1.0, (double) SIDE_MAX / MAX (width, height));
  w = MAX (1, (int) (width * scale));
  h = MAX (1, (int) (height * scale));
  /* what is see-through lies on white; the JPEG is written without an alpha channel */
  small = gdk_pixbuf_new (GDK_COLORSPACE_RGB, FALSE, 8, w, h);
  if (!small)
    {
      g_set_error_literal (error, GDK_PIXBUF_ERROR, GDK_PIXBUF_ERROR_INSUFFICIENT_MEMORY, "no memory for the photo");
      return NULL;
    }
  gdk_pixbuf_fill (small, 0xffffffff);
  gdk_pixbuf_composite (upright, small, 0, 0, w, h, 0, 0, (double) w / width, (double) h / height,
                        GDK_INTERP_BILINEAR, 255);
  for (int quality = 85;; quality -= 15)
    {
      char *jpeg = NULL;
      g_autofree char *q = g_strdup_printf ("%d", quality);
      gsize length = 0;

      if (!gdk_pixbuf_save_to_buffer (small, &jpeg, &length, "jpeg", error, "quality", q, NULL))
        return NULL;
      if (length <= BYTES_MAX || quality <= 40)
        return g_bytes_new_take (jpeg, length);
      g_free (jpeg);
    }
}

static void
small_thread (GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
  GError *error = NULL;
  GBytes *jpeg = vibe_photo_small (data, &error);

  if (jpeg)
    g_task_return_pointer (task, jpeg, (GDestroyNotify) g_bytes_unref);
  else
    g_task_return_error (task, error);
}

static void
on_small (GObject *source, GAsyncResult *result, gpointer data)
{
  Ask *ask = data;
  g_autoptr (GError) error = NULL;
  GBytes *jpeg = g_task_propagate_pointer (G_TASK (result), &error);

  if (error)
    g_message ("photo: %s", error->message);
  if (ask->anchor)
    ask->ready (jpeg, jpeg ? NULL : _("The photo could not be opened"), ask->data);
  else
    g_clear_pointer (&jpeg, g_bytes_unref);
  ask_free (ask);
}

static void
take (Ask *ask, const char *path)
{
  g_autoptr (GTask) task = g_task_new (NULL, NULL, on_small, ask);

  g_task_set_task_data (task, g_strdup (path), g_free);
  g_task_run_in_thread (task, small_thread);
}

static void
fail (Ask *ask, const char *why)
{
  if (ask->anchor)
    ask->ready (NULL, why, ask->data);
  ask_free (ask);
}

/* ---------------- from the Gallery, or a file ---------------- */

static void
on_file (GObject *source, GAsyncResult *result, gpointer data)
{
  Ask *ask = data;
  g_autoptr (GFile) file = gtk_file_dialog_open_finish (GTK_FILE_DIALOG (source), result, NULL);
  g_autofree char *path = file ? g_file_get_path (file) : NULL;

  if (path)
    take (ask, path);
  else
    ask_free (ask);
}

static void
from_file (Ask *ask)
{
  g_autoptr (GtkFileDialog) dialog = gtk_file_dialog_new ();
  g_autoptr (GtkFileFilter) pictures = gtk_file_filter_new ();

  gtk_file_filter_add_mime_type (pictures, "image/*");
  gtk_file_dialog_set_default_filter (dialog, pictures);
  gtk_file_dialog_open (dialog, GTK_WINDOW (gtk_widget_get_root (ask->anchor)), NULL, on_file, ask);
}

static void
on_picked (GObject *source, GAsyncResult *result, gpointer data)
{
  Ask *ask = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  g_autoptr (GVariant) results = NULL;
  g_autofree const char **uris = NULL;
  g_autofree char *path = NULL;
  guint32 response = 1;

  if (!ask->anchor)
    {
      ask_free (ask);
      return;
    }
  if (!reply)
    {
      /* no Gallery, or one without the pick mode: the file dialog instead */
      g_message ("photo: could not ask the Gallery: %s", error->message);
      from_file (ask);
      return;
    }
  g_variant_get (reply, "(u@a{sv})", &response, &results);
  if (response == 0 && g_variant_lookup (results, "uris", "^a&s", &uris) && uris[0])
    path = g_filename_from_uri (uris[0], NULL, NULL);
  if (path)
    take (ask, path);
  else
    ask_free (ask);
}

static void
from_gallery (gpointer data)
{
  Ask *ask = data;
  GApplication *app = g_application_get_default ();
  GDBusConnection *bus = app ? g_application_get_dbus_connection (app) : NULL;
  g_autoptr (GDesktopAppInfo) gallery = g_desktop_app_info_new ("vibeos.Gallery.desktop");
  g_autoptr (GdkAppLaunchContext) context = NULL;
  g_autofree char *token = NULL;
  static const char *const pictures[] = { "image/*", NULL };
  GVariantBuilder options;

  if (!ask->anchor)
    {
      ask_free (ask);
      return;
    }
  if (!bus || !gallery)
    {
      from_file (ask);
      return;
    }
  /* the token that brings the Gallery's window to the front (xdg-activation) */
  context = gdk_display_get_app_launch_context (gtk_widget_get_display (ask->anchor));
  token = g_app_launch_context_get_startup_notify_id (G_APP_LAUNCH_CONTEXT (context), G_APP_INFO (gallery), NULL);
  g_variant_builder_init (&options, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (&options, "{sv}", "mime-types", g_variant_new_strv (pictures, -1));
  if (token && *token)
    g_variant_builder_add (&options, "{sv}", "activation-token", g_variant_new_string (token));
  /* it answers when the user is done: no timeout */
  g_dbus_connection_call (bus, "vibeos.Gallery", "/vibeos/Gallery", "vibeos.Gallery.Picker1", "Pick",
                          g_variant_new ("(a{sv})", &options), G_VARIANT_TYPE ("(ua{sv})"), G_DBUS_CALL_FLAGS_NONE,
                          G_MAXINT, NULL, on_picked, ask);
}

/* ---------------- with the Camera ---------------- */

/* the newest photo the Camera saved (Pictures/Camera) since it was opened; NULL when there is none */
static char *
newest_photo (gint64 since)
{
  const char *pictures = g_get_user_special_dir (G_USER_DIRECTORY_PICTURES);
  g_autofree char *dir = g_build_filename (pictures ? pictures : g_get_home_dir (), "Camera", NULL);
  g_autoptr (GDir) d = g_dir_open (dir, 0, NULL);
  char *newest = NULL;
  const char *name;
  gint64 best = since / G_USEC_PER_SEC - 1;

  while (d && (name = g_dir_read_name (d)))
    {
      g_autofree char *path = g_build_filename (dir, name, NULL);
      g_autofree char *lower = g_ascii_strdown (name, -1);
      GStatBuf st;

      if ((g_str_has_suffix (lower, ".jpg") || g_str_has_suffix (lower, ".jpeg") || g_str_has_suffix (lower, ".png"))
          && g_stat (path, &st) == 0 && (gint64) st.st_mtime > best)
        {
          best = st.st_mtime;
          g_free (newest);
          newest = g_steal_pointer (&path);
        }
    }
  return newest;
}

static void on_waited (Ask *ask, GClosure *closure);

static void
on_back (GtkWindow *window, GParamSpec *pspec, Ask *ask)
{
  g_autofree char *photo = NULL;

  if (!gtk_window_is_active (window))
    return;
  photo = newest_photo (ask->since);
  if (photo && ask->anchor)
    {
      Ask *next = g_new0 (Ask, 1);

      g_set_weak_pointer (&next->anchor, ask->anchor);
      next->ready = ask->ready;
      next->data = ask->data;
      take (next, photo);
    }
  /* once: `ask` goes with it (on_waited) */
  g_signal_handler_disconnect (window, ask->active);
}

static void
on_waited (Ask *ask, GClosure *closure)
{
  ask_free (ask);
}

static void
with_camera (gpointer data)
{
  Ask *ask = data;
  g_autoptr (GDesktopAppInfo) camera = g_desktop_app_info_new ("vibeos.Camera.desktop");
  g_autoptr (GError) error = NULL;
  GtkWindow *window = ask->anchor ? GTK_WINDOW (gtk_widget_get_root (ask->anchor)) : NULL;

  if (!window)
    {
      ask_free (ask);
      return;
    }
  ask->since = g_get_real_time ();
  if (!camera || !g_app_info_launch (G_APP_INFO (camera), NULL, NULL, &error))
    {
      if (error)
        g_warning ("photo: could not open the Camera: %s", error->message);
      fail (ask, _("The Camera could not be opened"));
      return;
    }
  /* (a window closed meanwhile takes it along) */
  ask->active = g_signal_connect_data (window, "notify::is-active", G_CALLBACK (on_back), ask,
                                       (GClosureNotify) on_waited, 0);
}

/* ---------------- the question ---------------- */

typedef struct {
  GtkWidget *anchor;            /* weak */
  VibePhotoReady ready;
  gpointer data;
} Menu;

static Ask *
ask_of (Menu *menu)
{
  Ask *ask = g_new0 (Ask, 1);

  g_set_weak_pointer (&ask->anchor, menu->anchor);
  ask->ready = menu->ready;
  ask->data = menu->data;
  return ask;
}

static void
on_gallery_row (gpointer data)
{
  from_gallery (ask_of (data));
}

static void
on_camera_row (gpointer data)
{
  with_camera (ask_of (data));
}

static void
menu_free (gpointer data)
{
  Menu *menu = data;

  g_clear_weak_pointer (&menu->anchor);
  g_free (menu);
}

void
vibe_photo_ask (GtkWidget *anchor, VibePhotoReady ready, gpointer data)
{
  VibeosMenu *menu = vibeos_menu_new ();
  Menu *m = g_new0 (Menu, 1);

  g_set_weak_pointer (&m->anchor, anchor);
  m->ready = ready;
  m->data = data;
  g_object_set_data_full (G_OBJECT (anchor), "vibe-photo-menu", m, menu_free);
  vibeos_menu_append (menu, _("Choose from Gallery"), on_gallery_row, m);
  vibeos_menu_append (menu, _("Take photo"), on_camera_row, m);
  vibeos_menu_present (menu, anchor);
}
