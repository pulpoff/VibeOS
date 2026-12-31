/* The cameras of a facing on one zoom axis (cam-devices.h): the main camera is 1×, a camera whose sensor is in the
 * lens table is placed by it, one that is not is left out, and the zoom picks the camera. And what a camera says of
 * itself, read as libcamera 0.7 and as 0.8 write it: its facing and its pixels decide which camera is the main one. */
#include "cam-devices.h"

#include <gst/gst.h>

static CamCamera *
camera (GPtrArray *cameras, const char *id, const char *model, CamFacing facing, int megapixels)
{
  CamCamera *c = g_new0 (CamCamera, 1);

  c->id = g_strdup (id);
  c->model = g_strdup (model);
  c->facing = facing;
  c->pixels_w = megapixels * 1000;
  c->pixels_h = 1000;
  g_ptr_array_add (cameras, c);
  return c;
}

static void
free_camera (gpointer data)
{
  CamCamera *c = data;

  g_free (c->id);
  g_free (c->model);
  g_free (c);
}

/* a Galaxy S10e: a 12 MP main and a 16 MP ultrawide on the back, one on the front */
static void
test_wide_and_main (void)
{
  g_autoptr(GPtrArray) cameras = g_ptr_array_new_with_free_func (free_camera);
  CamCamera *main = camera (cameras, "main", "s5k2l4", CAM_FACING_BACK, 12);
  CamCamera *wide = camera (cameras, "wide", "s5k3p9", CAM_FACING_BACK, 8);
  CamCamera *front = camera (cameras, "front", "s5k3j1", CAM_FACING_FRONT, 10);
  g_autoptr(GPtrArray) lenses = NULL;

  cam_devices_place (cameras);
  g_assert_cmpfloat (main->zoom_ratio, ==, 1);
  g_assert_cmpfloat (wide->zoom_ratio, ==, 0.5);
  g_assert_cmpfloat (front->zoom_ratio, ==, 1);

  lenses = cam_devices_lenses_for (cameras, CAM_FACING_BACK);
  g_assert_cmpuint (lenses->len, ==, 2);
  g_assert_true (lenses->pdata[0] == wide);        /* the widest first */
  g_assert_true (lenses->pdata[1] == main);

  /* the zoom picks the camera: the widest at 0.5, the main from 1 */
  g_assert_true (cam_devices_lens_at (lenses, 0.5) == wide);
  g_assert_true (cam_devices_lens_at (lenses, 0.99) == wide);
  g_assert_true (cam_devices_lens_at (lenses, 1) == main);
  g_assert_true (cam_devices_lens_at (lenses, 8) == main);
  /* below the widest there is, the widest */
  g_assert_true (cam_devices_lens_at (lenses, 0.1) == wide);
}

/* a camera whose sensor is not in the table is not offered, and does not take the main one's place */
static void
test_unknown_sensor_hidden (void)
{
  g_autoptr(GPtrArray) cameras = g_ptr_array_new_with_free_func (free_camera);
  CamCamera *main = camera (cameras, "main", "imx999", CAM_FACING_BACK, 50);
  CamCamera *other = camera (cameras, "other", "imx998", CAM_FACING_BACK, 8);
  g_autoptr(GPtrArray) lenses = NULL;

  cam_devices_place (cameras);
  g_assert_cmpfloat (main->zoom_ratio, ==, 1);
  g_assert_cmpfloat (other->zoom_ratio, ==, 0);
  lenses = cam_devices_lenses_for (cameras, CAM_FACING_BACK);
  g_assert_cmpuint (lenses->len, ==, 1);
  g_assert_true (lenses->pdata[0] == main);
}

/* a dual front camera is one zoom range too, and the back's cameras are not mixed into it */
static void
test_dual_front (void)
{
  g_autoptr(GPtrArray) cameras = g_ptr_array_new_with_free_func (free_camera);
  CamCamera *back = camera (cameras, "back", "s5k2l4", CAM_FACING_BACK, 12);
  CamCamera *front = camera (cameras, "front", "s5k3j1", CAM_FACING_FRONT, 10);
  CamCamera *front_wide = camera (cameras, "front-wide", "s5k3p9", CAM_FACING_FRONT, 8);
  g_autoptr(GPtrArray) lenses = NULL;
  g_autoptr(GPtrArray) back_lenses = NULL;

  cam_devices_place (cameras);
  lenses = cam_devices_lenses_for (cameras, CAM_FACING_FRONT);
  g_assert_cmpuint (lenses->len, ==, 2);
  g_assert_true (lenses->pdata[0] == front_wide);
  g_assert_true (lenses->pdata[1] == front);
  back_lenses = cam_devices_lenses_for (cameras, CAM_FACING_BACK);
  g_assert_cmpuint (back_lenses->len, ==, 1);
  g_assert_true (back_lenses->pdata[0] == back);
}

static void
test_none (void)
{
  g_autoptr(GPtrArray) cameras = g_ptr_array_new_with_free_func (free_camera);
  g_autoptr(GPtrArray) lenses = NULL;

  cam_devices_place (cameras);
  lenses = cam_devices_lenses_for (cameras, CAM_FACING_BACK);
  g_assert_cmpuint (lenses->len, ==, 0);
  g_assert_null (cam_devices_lens_at (lenses, 1));
}

/* the cameras of @texts, each a device's "camera-properties" as gst_structure_to_string gives them */
static GPtrArray *
cameras_from_texts (const char *const *texts)
{
  GPtrArray *cameras = g_ptr_array_new_with_free_func (free_camera);

  for (; *texts; texts++)
    {
      g_autoptr(GstStructure) props = gst_structure_from_string (*texts, NULL);
      CamCamera *c = g_new0 (CamCamera, 1);

      g_assert_nonnull (props);
      cam_camera_read_props (c, props);
      g_ptr_array_add (cameras, c);
    }
  cam_devices_place (cameras);
  return cameras;
}

/* libcamera 0.7.2 on a Galaxy S10e: "CameraLocationBack", PixelArraySize */
static void
test_props_0_7 (void)
{
  static const char *const texts[] = {
    "camera-properties, api.libcamera.PipelineHandler=(string)simple, api.libcamera.PixelArrayActiveAreas=(int)"
      "< 0, 0, 4032, 3024 >, api.libcamera.PixelArraySize=(int)< 4032, 3024 >, api.libcamera.Rotation=(int)270, "
      "api.libcamera.Location=(string)CameraLocationBack, api.libcamera.Model=(string)s5k2l4;",
    "camera-properties, api.libcamera.PipelineHandler=(string)simple, api.libcamera.PixelArrayActiveAreas=(int)"
      "< 0, 0, 2304, 1728 >, api.libcamera.PixelArraySize=(int)< 2304, 1728 >, api.libcamera.Rotation=(int)270, "
      "api.libcamera.Location=(string)CameraLocationBack, api.libcamera.Model=(string)s5k3p9;",
    "camera-properties, api.libcamera.PipelineHandler=(string)simple, api.libcamera.PixelArrayActiveAreas=(int)"
      "< 0, 0, 3648, 2736 >, api.libcamera.PixelArraySize=(int)< 3648, 2736 >, api.libcamera.Rotation=(int)90, "
      "api.libcamera.Location=(string)CameraLocationFront, api.libcamera.Model=(string)s5k3j1;",
    NULL
  };
  g_autoptr(GPtrArray) cameras = cameras_from_texts (texts);
  CamCamera *main = cam_devices_main_for (cameras, CAM_FACING_BACK);
  CamCamera *front = cam_devices_main_for (cameras, CAM_FACING_FRONT);
  g_autoptr(GPtrArray) back_lenses = cam_devices_lenses_for (cameras, CAM_FACING_BACK);

  g_assert_nonnull (main);
  g_assert_cmpstr (main->model, ==, "s5k2l4");
  g_assert_cmpint (main->pixels_w, ==, 4032);
  g_assert_cmpint (main->pixels_h, ==, 3024);
  g_assert_cmpint (main->orientation, ==, 90);
  g_assert_nonnull (front);
  g_assert_cmpstr (front->model, ==, "s5k3j1");
  g_assert_cmpint (front->orientation, ==, 270);
  g_assert_cmpuint (back_lenses->len, ==, 2);
}

/* libcamera 0.8.0 on a POCO X3 NFC: "Back", PixelArrayArea, in the order it lists them. The main back camera is the
 * fifth, the front one the third; read as 0.7 writes them, all five were back cameras of no size, and the first alone,
 * the ultrawide, was offered. */
static void
test_props_0_8 (void)
{
  static const char *const texts[] = {
    "camera-properties, api.libcamera.PipelineHandler=(string)simple, api.libcamera.PixelArrayActiveAreas=(int)"
      "< 0, 0, 4208, 3120 >, api.libcamera.PixelArrayReadableArea=(int)< 0, 0, 4208, 3120 >, "
      "api.libcamera.PixelArrayArea=(int)< 0, 0, 4208, 3120 >, api.libcamera.Rotation=(int)270, "
      "api.libcamera.Location=(string)Back, api.libcamera.Model=(string)hi1337;",
    "camera-properties, api.libcamera.PipelineHandler=(string)simple, api.libcamera.PixelArrayArea=(int)"
      "< 0, 0, 1600, 1200 >, api.libcamera.Rotation=(int)270, api.libcamera.Location=(string)Back, "
      "api.libcamera.Model=(string)ov02b1b;",
    "camera-properties, api.libcamera.PipelineHandler=(string)simple, api.libcamera.PixelArrayArea=(int)"
      "< 0, 0, 5184, 3880 >, api.libcamera.Rotation=(int)270, api.libcamera.Location=(string)Front, "
      "api.libcamera.Model=(string)s5k3t2;",
    "camera-properties, api.libcamera.PipelineHandler=(string)simple, api.libcamera.PixelArrayArea=(int)"
      "< 0, 0, 1600, 1200 >, api.libcamera.Rotation=(int)270, api.libcamera.Location=(string)Back, "
      "api.libcamera.Model=(string)hi259;",
    "camera-properties, api.libcamera.PipelineHandler=(string)simple, api.libcamera.PixelArrayArea=(int)"
      "< 0, 0, 4624, 3472 >, api.libcamera.Rotation=(int)270, api.libcamera.Location=(string)Back, "
      "api.libcamera.Model=(string)imx682;",
    NULL
  };
  g_autoptr(GPtrArray) cameras = cameras_from_texts (texts);
  CamCamera *main = cam_devices_main_for (cameras, CAM_FACING_BACK);
  CamCamera *front = cam_devices_main_for (cameras, CAM_FACING_FRONT);

  g_assert_nonnull (main);
  g_assert_cmpstr (main->model, ==, "imx682");
  g_assert_cmpint (main->pixels_w, ==, 4624);
  g_assert_cmpint (main->pixels_h, ==, 3472);
  g_assert_cmpfloat (main->zoom_ratio, ==, 1);
  g_assert_nonnull (front);
  g_assert_cmpstr (front->model, ==, "s5k3t2");
  g_assert_cmpint (front->pixels_w, ==, 5184);
  g_assert_cmpfloat (front->zoom_ratio, ==, 1);
}

/* a camera that says nothing of itself: a back camera, upright, of no known size */
static void
test_props_none (void)
{
  CamCamera *c = g_new0 (CamCamera, 1);

  cam_camera_read_props (c, NULL);
  g_assert_cmpint (c->facing, ==, CAM_FACING_BACK);
  g_assert_cmpint (c->orientation, ==, 0);
  g_assert_cmpint (c->pixels_w, ==, 0);
  g_assert_null (c->model);
  free_camera (c);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  gst_init (NULL, NULL);
  g_test_add_func ("/lenses/wide-and-main", test_wide_and_main);
  g_test_add_func ("/lenses/unknown-sensor-hidden", test_unknown_sensor_hidden);
  g_test_add_func ("/lenses/dual-front", test_dual_front);
  g_test_add_func ("/lenses/none", test_none);
  g_test_add_func ("/lenses/props-libcamera-0.7", test_props_0_7);
  g_test_add_func ("/lenses/props-libcamera-0.8", test_props_0_8);
  g_test_add_func ("/lenses/props-none", test_props_none);
  return g_test_run ();
}
