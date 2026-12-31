/* wallet-scan: see wallet-scan.h.
 *
 * The camera, its opening off the main thread with its tries again, and the viewfinder are the Camera app's
 * (apps/camera/src). Two readers take a frame each, over and over: one reads the picture as it is, which suits the
 * number, the other an evened out one, which suits the date (wallet-scan-image.h). A number has its check digit
 * against misreads; a date has nothing, so it is taken from the evened out picture alone, which gave no wrong one on
 * the test cards while the plain one did. Both count once they were read twice.
 *
 * The pictures are made on the main loop, SLICE_US at a time between two frames of the window, in buffers that each
 * reader keeps; tesseract is a process, and its text comes back as an event. */
#include "wallet-scan.h"

#include <string.h>
#include <vibeos.h>

#include "cam-constants.h"
#include "cam-devices.h"
#include "cam-shutdown.h"
#include "cam-startup.h"
#include "cam-viewfinder.h"
#include "wallet-scan-image.h"
#include "wallet-scan-text.h"

#define PIXELS         (1920 * 1440) /* the stream's size: a card in the guide is then some 900 pixels wide */
#define CARD_ASPECT    (85.6 / 53.98)
#define READS_TO_TRUST 2
#define EXPIRY_WAIT_S  5             /* the number read, how long to go on for the date */
#define HELP_AFTER_S   10
#define SLICE_US       2000          /* of a picture at a time: a refresh of 8 ms keeps its time */

enum { PLAIN, EVEN, N_READERS };

typedef struct {
  GtkWidget         *page, *view, *guide, *hint, *retry;
  WalletScanDoneFunc done;
  gpointer           data;
  GSettings         *privacy;
  GtkWindow         *window;            /* while the page is mapped */
  CamCamera         *camera;            /* the one that streams for the page, NULL while none does */
  GHashTable        *reads;             /* a number or a date → how often it was read */
  char              *number, *expiry;
  guint              asked;             /* frames asked for */
  guint              help_timer, finish_timer;
} Scan;

/* the page that is open, and its number: a frame or a text may come in after its page has gone */
static Scan *scan;
static guint scan_serial;

/* the cameras and the one pipeline of the process (cam-pipeline.h: it cannot be made twice), kept when the page goes */
static struct {
  GPtrArray   *cameras;
  CamPipeline *pipeline;
  char        *error;
  gboolean     starting;
} camera;

/* the two readers of the process, with their buffers: a text may still come when its page has gone, and the page after
 * it waits for the reader */
typedef struct {
  gboolean         busy;                /* from the asking for a frame to its text */
  guint            serial;              /* the page it reads for */
  int              orientation;
  const char      *layout;              /* tesseract's page segmentation mode */
  graphene_rect_t  card;
  WalletScanImage *image;
  gint64           asked, came;         /* when the frame was asked for, and when it came */
} Reader;

static Reader readers[N_READERS];

static void sync_camera (void);
static void read_next (int reader);

/* ---- what the page says ---- */

static void
say (const char *text, gboolean retry)
{
  gtk_label_set_text (GTK_LABEL (scan->hint), text);
  gtk_widget_set_visible (scan->retry, retry);
}

static void
leave (GtkWidget *page)
{
  GtkWidget *stack = gtk_widget_get_ancestor (page, VIBEOS_TYPE_PAGE_STACK);

  if (stack && vibeos_page_stack_get_top (VIBEOS_PAGE_STACK (stack)) == page)
    vibeos_page_stack_pop (VIBEOS_PAGE_STACK (stack));
}

/* ---- the reading ---- */

static gboolean
on_finish (gpointer data)
{
  GtkWidget *page = scan->page;
  WalletScanDoneFunc done = scan->done;

  scan->finish_timer = 0;
  g_debug ("scan: done%s", scan->expiry ? "" : ", without an expiry");
  scan->done = NULL;            /* once: the other reader may still answer while the page goes */
  done (scan->number, scan->expiry, scan->data);
  leave (page);
  return G_SOURCE_REMOVE;
}

/* counts a value read; TRUE when it was read often enough to be believed */
static gboolean
count (const char *value)
{
  int n = value ? GPOINTER_TO_INT (g_hash_table_lookup (scan->reads, value)) + 1 : 0;

  if (value)
    g_hash_table_replace (scan->reads, g_strdup (value), GINT_TO_POINTER (n));
  return n >= READS_TO_TRUST;
}

/* the reader is free: for the page after the one it read for, if there is one by now */
static void
rest (Reader *reader)
{
  reader->busy = FALSE;
  if (scan && scan->done && scan->camera && reader->serial != scan_serial)
    read_next (reader - readers);
}

static void
cannot_read (Reader *reader, const char *why)
{
  g_warning ("scan: %s", why);
  if (scan && reader->serial == scan_serial)
    say ("The card cannot be read on this phone. Enter its details by hand.", FALSE);
  rest (reader);
}

static void
on_text (GObject *process, GAsyncResult *result, gpointer data)
{
  Reader *reader = data;
  gboolean even = reader == &readers[EVEN];
  g_autoptr (GBytes) bytes = NULL;
  g_autoptr (GError) error = NULL;

  if (!g_subprocess_communicate_finish (G_SUBPROCESS (process), result, &bytes, NULL, &error)) {
    cannot_read (reader, error->message);
    return;
  }
  if (!scan || reader->serial != scan_serial || !scan->done) {
    rest (reader);
    return;
  }

  g_autofree char *text = g_strndup (g_bytes_get_data (bytes, NULL), g_bytes_get_size (bytes));
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  g_autofree char *pan = wallet_scan_find_pan (text);
  g_autofree char *exp = even ? wallet_scan_find_expiry (text, g_date_time_get_year (now)) : NULL;

  /* what was found, never what it says */
  g_debug ("scan: reader %d: frame after %d ms, read in %d ms:%s%s", even ? EVEN : PLAIN,
           (int) ((reader->came - reader->asked) / 1000), (int) ((g_get_monotonic_time () - reader->came) / 1000),
           pan ? " number" : "", exp ? " expiry" : "");
  reader->busy = FALSE;
  if (!scan->number && count (pan)) {
    scan->number = g_strdup (pan);
    g_clear_handle_id (&scan->help_timer, g_source_remove);
    gtk_widget_add_css_class (scan->guide, "found");
    say ("Number read. Looking for the expiry…", FALSE);
    scan->finish_timer = g_timeout_add_seconds (EXPIRY_WAIT_S, on_finish, NULL);
  }
  if (!scan->expiry && count (exp))
    scan->expiry = g_strdup (exp);
  if (scan->number && scan->expiry) {
    if (scan->finish_timer)
      g_source_remove (scan->finish_timer);
    on_finish (NULL);
    return;
  }
  if (scan->camera)
    read_next (reader - readers);
}

static void
read_text (Reader *reader)
{
  g_autoptr (GBytes) image = wallet_scan_image_get (reader->image);
  g_autoptr (GError) error = NULL;
  g_autoptr (GSubprocessLauncher) launcher = NULL;
  g_autoptr (GSubprocess) process = NULL;

  launcher = g_subprocess_launcher_new (G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE
                                        | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
  /* one thread each: its own several only wait for each other on a picture this small */
  g_subprocess_launcher_setenv (launcher, "OMP_THREAD_LIMIT", "1", TRUE);
  process = g_subprocess_launcher_spawn (launcher, &error, "tesseract", "stdin", "stdout", "--psm", reader->layout,
                                         "-l", "eng", NULL);
  if (process)
    g_subprocess_communicate_async (process, image, NULL, on_text, reader);
  else
    cannot_read (reader, error->message);
}

/* a slice of the picture, after what the window has to do */
static gboolean
on_slice (gpointer data)
{
  Reader *reader = data;
  gint64 end = g_get_monotonic_time () + SLICE_US;

  if (!scan || reader->serial != scan_serial) {
    rest (reader);
    return G_SOURCE_REMOVE;
  }
  while (wallet_scan_image_step (reader->image))
    if (g_get_monotonic_time () >= end)
      return G_SOURCE_CONTINUE;
  read_text (reader);
  return G_SOURCE_REMOVE;
}

/* where the guide is on the whole picture, 0 to 1, with a little around it: a card is not held exactly */
static gboolean
find_card (graphene_rect_t *card)
{
  graphene_rect_t guide;
  int fw, fh;
  double w = gtk_widget_get_width (scan->view), h = gtk_widget_get_height (scan->view);

  cam_pipeline_get_size (camera.pipeline, &fw, &fh);
  if (!fw || !fh || w <= 0 || h <= 0 || !gtk_widget_compute_bounds (scan->guide, scan->view, &guide))
    return FALSE;
  if (scan->camera->orientation % 180) {
    int t = fw;
    fw = fh;
    fh = t;
  }
  graphene_rect_inset (&guide, -guide.size.width * .03f, -guide.size.height * .03f);
  /* the picture covers the view: its longer side stands out on both ends */
  double scale = MAX (w / fw, h / fh);
  graphene_rect_init (card, .5 + (guide.origin.x - w / 2) / (fw * scale), .5 + (guide.origin.y - h / 2) / (fh * scale),
                      guide.size.width / (fw * scale), guide.size.height / (fh * scale));
  return TRUE;
}

static void
on_frame (GstSample *sample, gpointer data)
{
  g_autoptr (GstSample) frame = sample;
  Reader *reader = data;

  /* no frame: the stream stopped, and the next "streaming" starts the reader again */
  if (!scan || reader->serial != scan_serial || !frame || !scan->camera || !find_card (&reader->card)) {
    rest (reader);
    return;
  }
  reader->orientation = scan->camera->orientation;
  reader->came = g_get_monotonic_time ();
  if (!reader->image)
    reader->image = wallet_scan_image_new ();
  if (wallet_scan_image_start (reader->image, frame, &reader->card, reader->orientation, reader == &readers[EVEN]))
    g_idle_add (on_slice, reader);
  else
    cannot_read (reader, "a frame that cannot be read");
}

static void
read_next (int which)
{
  Reader *reader = &readers[which];

  if (reader->busy)
    return;
  reader->busy = TRUE;
  reader->serial = scan_serial;
  /* one block of lines, or whatever text there is, wherever it stands: each finds dates that the other misses */
  reader->layout = which == EVEN && scan->asked++ % 2 == 0 ? "11" : "6";
  reader->asked = g_get_monotonic_time ();
  cam_pipeline_grab (camera.pipeline, on_frame, reader);
}

/* ---- the camera ---- */

static gboolean
on_help (gpointer data)
{
  scan->help_timer = 0;
  say ("Hold the card flat and closer, so that it fills the frame, in good light and without a reflection.", FALSE);
  return G_SOURCE_REMOVE;
}

static void
on_streaming (CamPipeline *pipeline, gpointer data)
{
  if (!scan || !scan->camera)
    return;
  cam_viewfinder_set_paintable (CAM_VIEWFINDER (scan->view), cam_pipeline_get_paintable (pipeline));
  if (!scan->number) {
    say ("Hold the card inside the frame. Its number and expiry are read by themselves.", FALSE);
    if (!scan->help_timer)
      scan->help_timer = g_timeout_add_seconds (HELP_AFTER_S, on_help, NULL);
  }
  for (int i = 0; i < N_READERS; i++)
    read_next (i);
}

static void
on_error (CamPipeline *pipeline, int error, const char *detail, gpointer data)
{
  g_message ("scan: camera error %d: %s", error, detail ? detail : "");
  if (!scan || error == CAM_PIPELINE_ERROR_RECOVERABLE)
    return;
  g_clear_handle_id (&scan->help_timer, g_source_remove);
  say (error == CAM_PIPELINE_ERROR_BUSY ? "The camera is in use by another app. Close it, then try again."
                                        : "The camera did not start.", TRUE);
}

static void
on_started (GPtrArray *cameras, CamPipeline *pipeline, GError *error, gpointer data)
{
  camera.starting = FALSE;
  g_clear_pointer (&camera.cameras, g_ptr_array_unref);
  camera.cameras = cameras;
  camera.pipeline = pipeline;
  g_free (camera.error);
  camera.error = error ? g_strdup (error->message) : NULL;
  g_clear_error (&error);
  if (camera.error)
    g_warning ("scan: %s", camera.error);
  if (pipeline) {
    g_signal_connect (pipeline, "streaming", G_CALLBACK (on_streaming), NULL);
    g_signal_connect (pipeline, "error", G_CALLBACK (on_error), NULL);
  }
  if (!scan)
    return;
  if (!cameras->len)
    say ("No camera found.", TRUE);
  else
    sync_camera ();
}

/* Settings' Camera switch: libcamera is opened past PipeWire here, as in the Camera app, so it is kept to by hand */
static gboolean
camera_off (void)
{
  return scan->privacy && g_settings_get_boolean (scan->privacy, "disable-camera");
}

/* the camera runs while the page can be seen and Settings lets it */
static void
sync_camera (void)
{
  CamCamera *back;
  int width, height;

  if (!scan->window || gtk_window_is_suspended (scan->window) || camera_off ()) {
    if (scan->window && camera_off ())
      say ("Camera access is off. Turn it on in Settings, Security and privacy.", FALSE);
    g_clear_handle_id (&scan->help_timer, g_source_remove);
    scan->camera = NULL;
    if (camera.pipeline)
      cam_pipeline_stop (camera.pipeline);
    return;
  }
  if (scan->camera)
    return;
  say ("Starting the camera…", FALSE);
  if (camera.starting)
    return;
  if (!camera.pipeline) {
    /* a run that listed a camera is the last one (cam-startup.h) */
    if (camera.cameras && camera.cameras->len) {
      say ("The camera did not start.", FALSE);
      return;
    }
    camera.starting = TRUE;
    cam_startup_run (on_started, NULL);
    return;
  }

  back = cam_devices_main_for (camera.cameras, CAM_FACING_BACK);
  if (!back)
    back = camera.cameras->pdata[0];
  if (!cam_camera_pick_size (back, 4, 3, PIXELS, &width, &height)
      && !cam_camera_pick_size (back, 16, 9, PIXELS, &width, &height)) {
    width = 1280;
    height = 720;
  }
  scan->camera = back;
  cam_viewfinder_set_geometry (CAM_VIEWFINDER (scan->view), back->orientation, back->facing == CAM_FACING_FRONT, TRUE,
                               width, height);
  cam_pipeline_start (camera.pipeline, back->id, width, height);
}

static void
on_retry (GtkWidget *button, gpointer data)
{
  if (camera.pipeline)
    cam_pipeline_stop (camera.pipeline);
  scan->camera = NULL;
  sync_camera ();
}

/* ---- the page ---- */

static void
on_change (gpointer object, GParamSpec *pspec, gpointer data)
{
  if (scan)
    sync_camera ();
}

static void
on_privacy (GSettings *settings, const char *key, gpointer data)
{
  if (scan)
    sync_camera ();
}

static void
on_map (GtkWidget *page, gpointer data)
{
  scan->window = GTK_WINDOW (gtk_widget_get_root (page));
  g_signal_connect (scan->window, "notify::suspended", G_CALLBACK (on_change), NULL);
  sync_camera ();
}

static void
on_unmap (GtkWidget *page, gpointer data)
{
  if (!scan || scan->page != page || !scan->window)
    return;
  g_signal_handlers_disconnect_by_func (scan->window, on_change, NULL);
  scan->window = NULL;
  sync_camera ();
}

static void
on_back (gpointer bar, GtkWidget *page)
{
  leave (page);
}

static void
scan_free (gpointer data)
{
  Scan *self = data;

  if (scan == self)
    scan = NULL;
  g_clear_handle_id (&self->help_timer, g_source_remove);
  g_clear_handle_id (&self->finish_timer, g_source_remove);
  g_clear_object (&self->privacy);
  g_hash_table_unref (self->reads);
  g_free (self->number);
  g_free (self->expiry);
  g_free (self);
}

static GSettings *
privacy_settings (void)
{
  GSettingsSchemaSource *source = g_settings_schema_source_get_default ();
  g_autoptr (GSettingsSchema) schema = source ? g_settings_schema_source_lookup (source, "org.gnome.desktop.privacy",
                                                                                 TRUE) : NULL;

  return schema && g_settings_schema_has_key (schema, "disable-camera") ? g_settings_new_full (schema, NULL, NULL)
                                                                         : NULL;
}

GtkWidget *
wallet_scan_page_new (WalletScanDoneFunc done, gpointer data)
{
  static GtkCssProvider *css;
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0), *overlay = gtk_overlay_new (), *frame;

  if (!css)
    css = vibeos_css_load_string (
      ".wallet-scan { border-radius: 28px; background: black; }"
      /* the guide's shadow, larger than any view, dims what is outside the card */
      ".wallet-scan-guide { border: 2px solid white; border-radius: 14px; box-shadow: 0 0 0 3000px rgba(0,0,0,.45);"
      "  transition: border-color 200ms; }"
      ".wallet-scan-guide.found { border-color: @vibeos_primary; }", GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

  scan = g_new0 (Scan, 1);
  scan_serial++;
  scan->done = done;
  scan->data = data;
  scan->reads = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

  scan->view = cam_viewfinder_new (NULL);
  gtk_overlay_set_child (GTK_OVERLAY (overlay), scan->view);
  scan->guide = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class (scan->guide, "wallet-scan-guide");
  frame = gtk_aspect_frame_new (.5, .5, CARD_ASPECT, FALSE);
  gtk_aspect_frame_set_child (GTK_ASPECT_FRAME (frame), scan->guide);
  gtk_widget_set_margin_start (frame, 12);
  gtk_widget_set_margin_end (frame, 12);
  gtk_widget_set_can_target (frame, FALSE);
  gtk_overlay_add_overlay (GTK_OVERLAY (overlay), frame);
  gtk_widget_add_css_class (overlay, "wallet-scan");
  gtk_widget_set_overflow (overlay, GTK_OVERFLOW_HIDDEN);
  gtk_widget_set_vexpand (overlay, TRUE);
  gtk_widget_set_margin_start (overlay, 16);
  gtk_widget_set_margin_end (overlay, 16);
  gtk_accessible_update_property (GTK_ACCESSIBLE (overlay), GTK_ACCESSIBLE_PROPERTY_LABEL, "Camera", -1);
  gtk_box_append (GTK_BOX (box), overlay);

  scan->hint = vibeos_settings_note (box, "");
  gtk_accessible_update_property (GTK_ACCESSIBLE (scan->hint), GTK_ACCESSIBLE_PROPERTY_LABEL, "Scan card", -1);
  scan->retry = gtk_button_new_with_label ("Try again");
  gtk_widget_add_css_class (scan->retry, "vibeos-tonal-button");
  gtk_widget_set_halign (scan->retry, GTK_ALIGN_END);
  gtk_widget_set_margin_end (scan->retry, 16);
  gtk_widget_set_margin_bottom (scan->retry, 24);
  gtk_widget_set_visible (scan->retry, FALSE);
  g_signal_connect (scan->retry, "clicked", G_CALLBACK (on_retry), NULL);
  gtk_box_append (GTK_BOX (box), scan->retry);

  scan->page = vibeos_settings_page_new_fixed ("Scan card", box);
  g_object_set_data_full (G_OBJECT (scan->page), "wallet-scan", scan, scan_free);
  g_signal_connect (vibeos_settings_page_get_bar (scan->page), "back", G_CALLBACK (on_back), scan->page);
  g_signal_connect (scan->page, "map", G_CALLBACK (on_map), NULL);
  g_signal_connect (scan->page, "unmap", G_CALLBACK (on_unmap), NULL);
  scan->privacy = privacy_settings ();
  if (scan->privacy)
    g_signal_connect_object (scan->privacy, "changed::disable-camera", G_CALLBACK (on_privacy), scan->page, 0);
  return scan->page;
}

void
wallet_scan_shutdown (void)
{
  if (camera.pipeline)
    cam_pipeline_stop (camera.pipeline);
  if (!cam_shutdown_wait (CAM_MS_CLOSE_WAIT))
    g_warning ("scan: the camera is still closing, ending all the same");
}
