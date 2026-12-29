/* Camera card scanner: libcamerasrc preview + capture + OCR.
 *
 * OCR is done by the `tesseract` CLI (tesseract-ocr). It reads the card number
 * and expiry from a captured frame; the user can retry if OCR fails. */
#include "wallet-scan.h"

#include <glib/gstdio.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <string.h>
#include <stdlib.h>
#include <vibeos.h>
#include <spongy-gtk.h>

typedef struct ScanState ScanState;
typedef struct ScanUpdate ScanUpdate;

struct ScanState {
  VibeosSheet *sheet;
  GtkWidget *picture;
  GtkWidget *status;
  GtkWidget *error;
  WalletScanDoneFunc done;
  gpointer data;
  GstElement *pipeline;
  GstAppSink *appsink;
  GstSample *latest;
};

struct ScanUpdate {
  GObject *sheet;
  ScanState *state;
  GstSample *sample;
};

static void scan_clear_error (ScanState *state);
static void scan_set_error (ScanState *state, const char *message);
static void scan_state_free (gpointer data);

static GdkTexture *
texture_from_sample (GstSample *sample)
{
  GstCaps *caps = gst_sample_get_caps (sample);
  GstVideoInfo info;
  GstBuffer *buffer = gst_sample_get_buffer (sample);
  GstVideoFrame frame;
  GdkTexture *texture = NULL;

  if (!caps || !buffer || !gst_video_info_from_caps (&info, caps))
    return NULL;
  if (GST_VIDEO_INFO_FORMAT (&info) != GST_VIDEO_FORMAT_RGBA)
    return NULL;
  if (!gst_video_frame_map (&frame, &info, buffer, GST_MAP_READ))
    return NULL;

  gsize size = (gsize) info.stride[0] * (info.height - 1) +
               (gsize) info.width * 4;
  GBytes *bytes = g_bytes_new (frame.data[0], size);
  texture = gdk_memory_texture_new (info.width, info.height,
                                    GDK_MEMORY_R8G8B8A8, bytes,
                                    info.stride[0]);
  g_bytes_unref (bytes);
  gst_video_frame_unmap (&frame);
  return texture;
}

static gboolean
scan_save_png (GstSample *sample, const char *path, GError **error)
{
  GstCaps *caps = gst_sample_get_caps (sample);
  GstVideoInfo info;
  GstBuffer *buffer = gst_sample_get_buffer (sample);
  GstVideoFrame frame;
  gboolean ok = FALSE;

  if (!caps || !buffer || !gst_video_info_from_caps (&info, caps)) {
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "No video frame");
    return FALSE;
  }
  if (GST_VIDEO_INFO_FORMAT (&info) != GST_VIDEO_FORMAT_RGBA) {
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "Unsupported video format");
    return FALSE;
  }
  if (!gst_video_frame_map (&frame, &info, buffer, GST_MAP_READ)) {
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "Cannot map video frame");
    return FALSE;
  }

  GdkPixbuf *pixbuf = gdk_pixbuf_new_from_data ((const guchar *) frame.data[0],
                                                GDK_COLORSPACE_RGB, TRUE, 8,
                                                info.width, info.height,
                                                info.stride[0], NULL, NULL);
  if (pixbuf) {
    ok = gdk_pixbuf_save (pixbuf, path, "png", error, NULL);
    g_object_unref (pixbuf);
  }
  gst_video_frame_unmap (&frame);
  return ok;
}

static gboolean
extract_card_ocr (const char *ocr, char **out_pan, char **out_exp)
{
  GString *compact = g_string_new (NULL);
  for (const char *p = ocr ? ocr : ""; *p; p++) {
    if (g_ascii_isdigit (*p) || *p == '/')
      g_string_append_c (compact, *p);
  }
  if (compact->len == 0) {
    g_string_free (compact, TRUE);
    return FALSE;
  }

  char *slash = strrchr (compact->str, '/');
  if (slash) {
    size_t before = (size_t) (slash - compact->str);
    if (before < 14 || before - 2 > 19) {
      g_string_free (compact, TRUE);
      return FALSE;
    }
    const char *after = slash + 1;
    if (strlen (after) < 2) {
      g_string_free (compact, TRUE);
      return FALSE;
    }
    char month_buf[3] = { slash[-2], slash[-1], 0 };
    char year_buf[3] = { after[0], after[1], 0 };
    int month = atoi (month_buf);
    int year = atoi (year_buf);
    if (month < 1 || month > 12 || year < 0 || year > 99) {
      g_string_free (compact, TRUE);
      return FALSE;
    }
    *out_pan = g_strndup (compact->str, before - 2);
    *out_exp = g_strdup_printf ("%02d/%02d", month, year);
    g_string_free (compact, TRUE);
    return TRUE;
  }

  if (compact->len < 16 || compact->len > 23) {
    g_string_free (compact, TRUE);
    return FALSE;
  }
  size_t card_len = compact->len - 4;
  if (card_len < 12 || card_len > 19) {
    g_string_free (compact, TRUE);
    return FALSE;
  }
  char month_buf[3] = { compact->str[card_len], compact->str[card_len + 1], 0 };
  char year_buf[3] = { compact->str[card_len + 2], compact->str[card_len + 3], 0 };
  int month = atoi (month_buf);
  int year = atoi (year_buf);
  if (month < 1 || month > 12 || year < 0 || year > 99) {
    g_string_free (compact, TRUE);
    return FALSE;
  }
  *out_pan = g_strndup (compact->str, card_len);
  *out_exp = g_strdup_printf ("%02d/%02d", month, year);
  g_string_free (compact, TRUE);
  return TRUE;
}

static gboolean
run_ocr (const char *image_path, char **out_pan, char **out_exp,
         char **error_message)
{
  char *argv[] = {
    "tesseract", (char *) image_path, "stdout",
    "--psm", "6", "-l", "eng",
    "-c", "tessedit_char_whitelist=0123456789/",
    NULL
  };
  gchar *out = NULL;
  GError *spawn_error = NULL;
  int wait_status = 0;

  if (!g_spawn_sync (NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL,
                     &out, NULL, &wait_status, &spawn_error)) {
    g_free (out);
    *error_message = g_strdup_printf ("Tesseract failed: %s",
                                      spawn_error ? spawn_error->message : "unknown error");
    g_clear_error (&spawn_error);
    return FALSE;
  }

  GError *status_error = NULL;
  if (!g_spawn_check_wait_status (wait_status, &status_error)) {
    *error_message = g_strdup_printf ("Tesseract failed: %s",
                                      status_error ? status_error->message : "OCR error");
    g_clear_error (&status_error);
    g_free (out);
    return FALSE;
  }

  gboolean ok = extract_card_ocr (out, out_pan, out_exp);
  if (!ok)
    *error_message = g_strdup ("Could not read card number/expiry from the image");
  g_free (out);
  return ok;
}

static void
scan_clear_error (ScanState *state)
{
  gtk_label_set_text (GTK_LABEL (state->error), "");
  gtk_widget_set_visible (state->error, FALSE);
}

static void
scan_set_error (ScanState *state, const char *message)
{
  gtk_label_set_text (GTK_LABEL (state->error), message);
  gtk_widget_set_visible (state->error, TRUE);
}

static void
scan_update_free (gpointer data)
{
  ScanUpdate *update = data;
  if (!update)
    return;
  if (update->sheet)
    g_object_unref (update->sheet);
  if (update->sample)
    gst_sample_unref (update->sample);
  g_free (update);
}

static gboolean
scan_update_idle (gpointer data)
{
  ScanUpdate *update = data;
  ScanState *state = update->sheet
    ? g_object_get_data (update->sheet, "wallet-scan") : NULL;

  if (state && state->picture && update->sample) {
    GdkTexture *texture = texture_from_sample (update->sample);
    if (texture) {
      gtk_picture_set_paintable (GTK_PICTURE (state->picture),
                                 GDK_PAINTABLE (texture));
      g_object_unref (texture);
    }
    g_clear_pointer (&state->latest, gst_sample_unref);
    state->latest = gst_sample_ref (update->sample);
  }
  return G_SOURCE_REMOVE;
}

static GstFlowReturn
on_new_sample (GstAppSink *sink, gpointer data)
{
  ScanState *state = data;
  GstSample *sample = gst_app_sink_pull_sample (sink);
  if (!sample)
    return GST_FLOW_ERROR;

  ScanUpdate *update = g_new0 (ScanUpdate, 1);
  update->sheet = g_object_ref (G_OBJECT (state->sheet));
  update->state = state;
  update->sample = sample;
  if (!g_idle_add_full (G_PRIORITY_DEFAULT_IDLE, scan_update_idle, update,
                        scan_update_free))
    scan_update_free (update);
  return GST_FLOW_OK;
}

static void
scan_state_free (gpointer data)
{
  ScanState *state = data;
  if (!state)
    return;
  if (state->pipeline) {
    gst_element_set_state (state->pipeline, GST_STATE_NULL);
    gst_object_unref (state->pipeline);
    state->pipeline = NULL;
  }
  g_clear_pointer (&state->appsink, gst_object_unref);
  g_clear_pointer (&state->latest, gst_sample_unref);
  g_free (state);
}

static gboolean
scan_start (ScanState *state)
{
  GError *error = NULL;
  const char *launch =
    "libcamerasrc name=src ! capsfilter caps=\"video/x-raw,width=1280,height=720\" ! "
    "videoconvertscale ! video/x-raw,format=RGBA ! "
    "appsink name=sink emit-signals=true max-buffers=1 drop=true sync=false";

  state->pipeline = gst_parse_launch (launch, &error);
  if (!state->pipeline) {
    scan_set_error (state, error ? error->message : "Cannot start camera");
    g_clear_error (&error);
    return FALSE;
  }

  state->appsink = GST_APP_SINK (gst_bin_get_by_name (GST_BIN (state->pipeline), "sink"));
  if (!state->appsink) {
    scan_set_error (state, "Camera pipeline has no appsink");
    return FALSE;
  }
  g_signal_connect (state->appsink, "new-sample", G_CALLBACK (on_new_sample), state);

  GstStateChangeReturn ret = gst_element_set_state (state->pipeline, GST_STATE_PLAYING);
  if (ret == GST_STATE_CHANGE_FAILURE) {
    scan_set_error (state, "Could not start the camera stream");
    return FALSE;
  }
  ret = gst_element_get_state (state->pipeline, NULL, NULL, 2 * GST_SECOND);
  if (ret == GST_STATE_CHANGE_FAILURE) {
    scan_set_error (state, "The camera did not start");
    return FALSE;
  }
  return TRUE;
}

static void
on_cancel (GtkWidget *button, gpointer data)
{
  ScanState *state = data;
  vibeos_sheet_close (VIBEOS_SHEET (state->sheet));
}

static void
on_capture (GtkWidget *button, gpointer data)
{
  ScanState *state = data;
  scan_clear_error (state);

  if (!state->latest) {
    scan_set_error (state, "No camera frame yet; wait for the preview and try again.");
    return;
  }

  GstSample *sample = gst_sample_ref (state->latest);
  char *path = g_strdup_printf ("/tmp/vibeos-wallet-scan-%u.png", g_random_int ());
  GError *error = NULL;

  if (!scan_save_png (sample, path, &error)) {
    scan_set_error (state, error ? error->message : "Could not save camera frame");
    g_clear_error (&error);
    gst_sample_unref (sample);
    g_free (path);
    return;
  }
  gst_sample_unref (sample);

  char *pan = NULL;
  char *exp = NULL;
  char *ocr_error = NULL;
  gboolean ok = run_ocr (path, &pan, &exp, &ocr_error);
  g_unlink (path);
  g_free (path);

  if (!ok) {
    scan_set_error (state, ocr_error ? ocr_error : "Could not read the card");
    g_free (ocr_error);
    g_free (pan);
    g_free (exp);
    return;
  }
  g_free (ocr_error);

  if (state->done)
    state->done (pan, exp, state->data);

  g_free (pan);
  g_free (exp);
  vibeos_sheet_close (VIBEOS_SHEET (state->sheet));
}

static void
open_scan_sheet (ScanState *state)
{
  GtkWidget *content = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);

  state->error = gtk_label_new ("");
  gtk_label_set_xalign (GTK_LABEL (state->error), 0);
  gtk_label_set_wrap (GTK_LABEL (state->error), TRUE);
  gtk_widget_add_css_class (state->error, "vibeos-label-medium");
  gtk_widget_set_visible (state->error, FALSE);
  gtk_box_append (GTK_BOX (content), state->error);

  state->picture = gtk_picture_new ();
  gtk_picture_set_content_fit (GTK_PICTURE (state->picture), GTK_CONTENT_FIT_CONTAIN);
  gtk_picture_set_can_shrink (GTK_PICTURE (state->picture), TRUE);
  gtk_widget_set_vexpand (state->picture, TRUE);
  gtk_widget_add_css_class (state->picture, "vibeos-picture");
  gtk_box_append (GTK_BOX (content), state->picture);

  state->status = gtk_label_new ("Align the card number and expiry, then tap Capture card.");
  gtk_label_set_xalign (GTK_LABEL (state->status), 0);
  gtk_label_set_wrap (GTK_LABEL (state->status), TRUE);
  gtk_widget_add_css_class (state->status, "vibeos-label-medium");
  gtk_box_append (GTK_BOX (content), state->status);

  GtkWidget *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *cancel = vibeos_text_button_new ("Cancel");
  GtkWidget *capture = vibeos_text_button_new ("Capture card");
  g_signal_connect (cancel, "clicked", G_CALLBACK (on_cancel), state);
  g_signal_connect (capture, "clicked", G_CALLBACK (on_capture), state);
  gtk_box_append (GTK_BOX (buttons), cancel);
  gtk_box_append (GTK_BOX (buttons), capture);
  gtk_box_append (GTK_BOX (content), buttons);

  vibeos_sheet_set_full_height (state->sheet, TRUE);
  vibeos_sheet_set_content (state->sheet, content);
}

void
wallet_scan_present (GtkWidget *parent, WalletScanDoneFunc done, gpointer data)
{
  ScanState *state = g_new0 (ScanState, 1);
  state->sheet = VIBEOS_SHEET (vibeos_sheet_new ("Scan card"));
  state->done = done;
  state->data = data;
  g_object_set_data_full (G_OBJECT (state->sheet), "wallet-scan", state,
                          scan_state_free);

  open_scan_sheet (state);
  vibeos_sheet_present (state->sheet, parent);
  scan_start (state);
}
