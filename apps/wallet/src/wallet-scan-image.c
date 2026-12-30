/* wallet-scan-image: see wallet-scan-image.h. */
#include "wallet-scan-image.h"

#include <gst/video/video.h>
#include <string.h>

#define WIDTH      860  /* the picture's width: 10 pixels to a millimetre of the card */
#define EVEN_REACH 24   /* the surroundings a pixel is compared with, pixels each way */
#define EVEN_GAIN  3

typedef struct {
  const guint8 *r, *g, *b;      /* the first pixel's; all three the luma for a YUV frame */
  int           step, stride, width, height;
} Frame;

static inline int
luma (const Frame *f, int x, int y)
{
  gsize at = (gsize) CLAMP (y, 0, f->height - 1) * f->stride + CLAMP (x, 0, f->width - 1) * f->step;

  return (77 * f->r[at] + 150 * f->g[at] + 29 * f->b[at]) >> 8;
}

/* the frame at a point between its pixels */
static guint8
sample (const Frame *f, double x, double y)
{
  int ix = (int) x, iy = (int) y, u = (int) ((x - ix) * 64), v = (int) ((y - iy) * 64);

  return ((luma (f, ix, iy) * (64 - u) + luma (f, ix + 1, iy) * u) * (64 - v)
          + (luma (f, ix, iy + 1) * (64 - u) + luma (f, ix + 1, iy + 1) * u) * v) >> 12;
}

/* the mean of the pixels within `reach` of each one, from the sums over the picture's top left corners */
static void
box_mean (const guint8 *in, guint8 *out, int w, int h, int reach)
{
  g_autofree guint32 *sums = g_new0 (guint32, (gsize) (w + 1) * (h + 1));

  for (int y = 0; y < h; y++) {
    guint32 row = 0;
    for (int x = 0; x < w; x++) {
      row += in[y * w + x];
      sums[(y + 1) * (w + 1) + x + 1] = sums[y * (w + 1) + x + 1] + row;
    }
  }
  for (int y = 0; y < h; y++) {
    int y0 = MAX (y - reach, 0), y1 = MIN (y + reach + 1, h);
    for (int x = 0; x < w; x++) {
      int x0 = MAX (x - reach, 0), x1 = MIN (x + reach + 1, w);
      guint32 sum = sums[y1 * (w + 1) + x1] - sums[y0 * (w + 1) + x1] - sums[y1 * (w + 1) + x0] + sums[y0 * (w + 1) + x0];
      out[y * w + x] = sum / ((y1 - y0) * (x1 - x0));
    }
  }
}

static void
even_out (guint8 *grey, int w, int h)
{
  gsize size = (gsize) w * h, light = 0, dark = 0;
  g_autofree guint8 *soft = g_malloc (size), *around = g_malloc (size);

  /* two passes of a small box are near a Gaussian: the sensor's noise goes */
  box_mean (grey, soft, w, h, 1);
  box_mean (soft, grey, w, h, 1);
  box_mean (grey, around, w, h, EVEN_REACH);
  for (gsize i = 0; i < size; i++) {
    int v = 128 + (grey[i] - around[i]) * EVEN_GAIN;
    grey[i] = CLAMP (v, 0, 255);
    dark += grey[i] < 70;
    light += grey[i] >= 186;
  }
  if (light > dark)
    for (gsize i = 0; i < size; i++)
      grey[i] = 255 - grey[i];
}

GBytes *
wallet_scan_card_image (GstSample *frame, const graphene_rect_t *card, int orientation, gboolean even)
{
  GstVideoInfo info;
  GstVideoFrame map;
  Frame f;
  gboolean turned = orientation % 180 != 0;

  if (!gst_sample_get_caps (frame) || !gst_video_info_from_caps (&info, gst_sample_get_caps (frame))
      || !(GST_VIDEO_INFO_IS_RGB (&info) || GST_VIDEO_INFO_IS_YUV (&info) || GST_VIDEO_INFO_IS_GRAY (&info))
      || GST_VIDEO_INFO_COMP_DEPTH (&info, 0) != 8
      || !gst_video_frame_map (&map, &info, gst_sample_get_buffer (frame), GST_MAP_READ))
    return NULL;
  f.r = GST_VIDEO_FRAME_COMP_DATA (&map, 0);
  f.g = GST_VIDEO_INFO_IS_RGB (&info) ? GST_VIDEO_FRAME_COMP_DATA (&map, 1) : f.r;
  f.b = GST_VIDEO_INFO_IS_RGB (&info) ? GST_VIDEO_FRAME_COMP_DATA (&map, 2) : f.r;
  f.step = GST_VIDEO_FRAME_COMP_PSTRIDE (&map, 0);
  f.stride = GST_VIDEO_FRAME_COMP_STRIDE (&map, 0);
  f.width = GST_VIDEO_FRAME_WIDTH (&map);
  f.height = GST_VIDEO_FRAME_HEIGHT (&map);

  /* the card's rectangle in the upright picture's pixels */
  double pw = turned ? f.height : f.width, ph = turned ? f.width : f.height;
  double left = card->origin.x * pw, top = card->origin.y * ph;
  double scale = card->size.width * pw / WIDTH;
  int height = CLAMP ((int) (card->size.height * ph / scale), 1, 2 * WIDTH);
  g_autofree guint8 *grey = g_malloc ((gsize) WIDTH * height);

  for (int y = 0; y < height; y++)
    for (int x = 0; x < WIDTH; x++) {
      double ux = CLAMP (left + x * scale, 0, pw - 1), uy = CLAMP (top + y * scale, 0, ph - 1);

      grey[y * WIDTH + x] = orientation == 90 ? sample (&f, uy, f.height - 1 - ux)
                          : orientation == 180 ? sample (&f, f.width - 1 - ux, f.height - 1 - uy)
                          : orientation == 270 ? sample (&f, f.width - 1 - uy, ux) : sample (&f, ux, uy);
    }
  gst_video_frame_unmap (&map);
  if (even)
    even_out (grey, WIDTH, height);

  char head[32];
  int n = g_snprintf (head, sizeof head, "P5\n%d %d\n255\n", WIDTH, height);
  guint8 *pgm = g_malloc (n + (gsize) WIDTH * height);
  memcpy (pgm, head, n);
  memcpy (pgm + n, grey, (gsize) WIDTH * height);
  return g_bytes_new_take (pgm, n + (gsize) WIDTH * height);
}
