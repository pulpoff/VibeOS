/* The encoder is read from the cache and never probed unless asked: opening the app must not touch the hardware
 * encoder (the OnePlus 6T's Venus driver hangs in its STREAMOFF). */
#include "cam-encoder.h"

#include <gst/gst.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/utsname.h>

static void
test_no_cache_no_probe (void)
{
  g_assert_null (cam_encoder_get ());
  g_assert_null (cam_encoder_get ());
  g_assert_cmpuint (cam_encoder_probes_started (), ==, 0);
}

static void
test_cache_hit_no_probe (void)
{
  g_autoptr(GKeyFile) file = g_key_file_new ();
  g_autofree char *dir = g_build_filename (g_get_user_cache_dir (), "vibeos-camera", NULL);
  g_autofree char *path = g_build_filename (dir, "encoder.ini", NULL);
  g_autofree char *key = NULL;
  const CamEncoder *encoder;
  struct utsname u;

  uname (&u);
  key = g_strdup_printf ("%s %s", u.release, gst_version_string ());
  g_key_file_set_string (file, "encoder", "key", key);
  g_key_file_set_string (file, "encoder", "element", "x264enc");
  g_key_file_set_boolean (file, "encoder", "hd", TRUE);
  g_key_file_set_boolean (file, "encoder", "fhd", FALSE);
  g_assert_cmpint (g_mkdir_with_parents (dir, 0700), ==, 0);
  g_assert_true (g_key_file_save_to_file (file, path, NULL));

  encoder = cam_encoder_get ();
  g_assert_nonnull (encoder);
  g_assert_cmpstr (encoder->element, ==, "x264enc");
  g_assert_true (encoder->hd);
  g_assert_false (encoder->fhd);
  g_assert_cmpuint (cam_encoder_probes_started (), ==, 0);
}

/* no device file: every line exactly as before the device's [Camera] keys existed, and no HEVC */
static void
test_lines_unchanged_without_device (void)
{
  static const struct { const char *element; int bitrate; const char *line; } lines[] = {
    { "v4l2h264enc", 16000000, "v4l2h264enc extra-controls=\"controls,video_bitrate=16000000,video_gop_size=30\" ! h264parse" },
    { "vah264enc", 8000000, "vah264enc bitrate=8000 key-int-max=30 ! h264parse" },
    { "vah264lpenc", 8000000, "vah264lpenc bitrate=8000 key-int-max=30 ! h264parse" },
    { "vaapih264enc", 8000000, "vaapih264enc bitrate=8000 keyframe-period=30 ! h264parse" },
    { "x264enc", 8000000, "x264enc speed-preset=ultrafast tune=zerolatency bitrate=8000 key-int-max=30 ! h264parse" },
    { "openh264enc", 8000000, "openh264enc bitrate=8000000 gop-size=30 ! h264parse" },
    { "someh264enc", 8000000, "someh264enc ! h264parse" },
  };
  g_autofree char *none = g_build_filename (g_get_user_cache_dir (), "no-such-video.conf", NULL);

  cam_encoder_load_device (none);
  for (guint i = 0; i < G_N_ELEMENTS (lines); i++)
    {
      g_autofree char *line = cam_encoder_launch (lines[i].element, lines[i].bitrate);

      g_assert_cmpstr (line, ==, lines[i].line);
    }
  g_assert_null (cam_encoder_hevc ("v4l2h264enc"));
  g_assert_null (cam_encoder_hevc ("x264enc"));
}

/* a device that asks for them (the Galaxy S22's MFC) */
static void
test_lines_with_device_keys (void)
{
  g_autofree char *path = g_build_filename (g_get_user_cache_dir (), "video.conf", NULL);
  g_autofree char *h264 = NULL, *hevc = NULL, *x265 = NULL;

  g_assert_true (g_file_set_contents (path, "[Video]\nhwdec-codecs=h264,hevc\n[Camera]\nv4l2-rate-control=true\n"
                                            "v4l2-profile=true\nhevc=true\n", -1, NULL));
  cam_encoder_load_device (path);
  h264 = cam_encoder_launch ("v4l2h264enc", 16000000);
  hevc = cam_encoder_launch_rate ("v4l2h265enc", 48000000, 60);
  x265 = cam_encoder_launch_rate ("x265enc", 8000000, 120);
  g_assert_cmpstr (h264, ==, "v4l2h264enc extra-controls=\"controls,frame_level_rate_control_enable=1,"
                             "video_bitrate=16000000,video_gop_size=30\" ! video/x-h264,profile=high ! h264parse");
  g_assert_cmpstr (hevc, ==, "v4l2h265enc extra-controls=\"controls,frame_level_rate_control_enable=1,"
                             "video_bitrate=48000000,video_gop_size=60\" ! video/x-h265,profile=main ! h265parse");
  g_assert_cmpstr (x265, ==, "x265enc speed-preset=ultrafast tune=zerolatency bitrate=8000 key-int-max=120 ! h265parse");
  g_assert_true (cam_encoder_is_hevc ("v4l2h265enc"));
  g_assert_false (cam_encoder_is_hevc ("v4l2h264enc"));
  g_assert_null (cam_encoder_hevc ("openh264enc"));

  /* one key alone */
  g_assert_true (g_file_set_contents (path, "[Camera]\nv4l2-rate-control=true\n", -1, NULL));
  cam_encoder_load_device (path);
  g_clear_pointer (&h264, g_free);
  h264 = cam_encoder_launch ("v4l2h264enc", 16000000);
  g_assert_cmpstr (h264, ==, "v4l2h264enc extra-controls=\"controls,frame_level_rate_control_enable=1,"
                             "video_bitrate=16000000,video_gop_size=30\" ! h264parse");
  g_assert_null (cam_encoder_hevc ("v4l2h264enc"));
  g_unlink (path);
}

int
main (int argc, char **argv)
{
  g_autofree char *tmp = g_dir_make_tmp ("vibeos-camera-test-XXXXXX", NULL);

  g_setenv ("XDG_CACHE_HOME", tmp, TRUE);
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/encoder/no-cache-no-probe", test_no_cache_no_probe);
  g_test_add_func ("/encoder/cache-hit-no-probe", test_cache_hit_no_probe);
  g_test_add_func ("/encoder/lines-unchanged-without-device", test_lines_unchanged_without_device);
  g_test_add_func ("/encoder/lines-with-device-keys", test_lines_with_device_keys);
  return g_test_run ();
}
