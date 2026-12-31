/* wallet-scan-image: see wallet-scan-image.h. */
#include "wallet-scan-image.h"

#include <gst/video/video.h>
#include <string.h>

#define WIDTH      860  /* the picture's width: 10 pixels to a millimetre of the card */
#define EVEN_REACH 24   /* the surroundings a pixel is compared with, pixels each way */
#define EVEN_GAIN  3
#define MAX_HEIGHT (WIDTH * 3 / 4)       /* a card and what is around it are some 580 lines */
#define HEAD_ROOM  32
#define LINES      4    /* of a step */

typedef struct {
  const guint8 *r, *g, *b;      /* the first pixel's; all three the luma for a YUV frame */
  int           step, stride, width, height;
} Frame;

typedef enum { SAMPLE, SOFTEN, SOFTEN_MORE, SURROUNDINGS, STRETCH, INVERT, READY } Phase;

struct _WalletScanImage {
  Phase           phase;
  int             line, height;         /* the next line of the phase, and how many there are */
  gboolean        even;
  gsize           light, dark;

  /* while it samples */
  GstSample      *sample;
  GstVideoFrame   map;
  Frame           frame;
  int             orientation;
  double          left, top, scale, pw, ph;

  guint32         columns[WIDTH];       /* each column's sum over the lines around the one being made */
  guint8          pgm[HEAD_ROOM + WIDTH * MAX_HEIGHT];  /* the file's head ends where the picture starts */
  guint8          soft[WIDTH * MAX_HEIGHT], around[WIDTH * MAX_HEIGHT];
};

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

/* line `y` of the mean of the pixels within `reach` of each one, from sums that move along with it: the lines have to be
 * asked for in order */
static void
mean_line (WalletScanImage *self, const guint8 *in, guint8 *out, int reach, int y)
{
  int h = self->height, first = MAX (y - reach, 0), last = MIN (y + reach, h - 1), x1 = MIN (reach, WIDTH) - 1;
  guint32 sum = 0;

  if (y == 0) {
    memset (self->columns, 0, sizeof self->columns);
    for (int l = 0; l < last; l++)
      for (int x = 0; x < WIDTH; x++)
        self->columns[x] += in[l * WIDTH + x];
  }
  if (y == 0 || y + reach < h)
    for (int x = 0; x < WIDTH; x++)
      self->columns[x] += in[last * WIDTH + x];
  if (y - reach > 0)
    for (int x = 0; x < WIDTH; x++)
      self->columns[x] -= in[(y - reach - 1) * WIDTH + x];

  for (int x = 0; x <= x1; x++)
    sum += self->columns[x];
  for (int x = 0; x < WIDTH; x++) {
    int from = MAX (x - reach, 0), to = MIN (x + reach, WIDTH - 1);

    if (x + reach < WIDTH)
      sum += self->columns[x + reach];
    if (x - reach > 0)
      sum -= self->columns[x - reach - 1];
    out[y * WIDTH + x] = sum / ((last - first + 1) * (to - from + 1));
  }
}

static void
sample_line (WalletScanImage *self, guint8 *out, int y)
{
  const Frame *f = &self->frame;
  double uy = CLAMP (self->top + y * self->scale, 0, self->ph - 1);

  for (int x = 0; x < WIDTH; x++) {
    double ux = CLAMP (self->left + x * self->scale, 0, self->pw - 1);

    out[y * WIDTH + x] = self->orientation == 90 ? sample (f, uy, f->height - 1 - ux)
                       : self->orientation == 180 ? sample (f, f->width - 1 - ux, f->height - 1 - uy)
                       : self->orientation == 270 ? sample (f, f->width - 1 - uy, ux) : sample (f, ux, uy);
  }
}

static void
stretch_line (WalletScanImage *self, guint8 *grey, int y)
{
  const guint8 *around = self->around + y * WIDTH;

  grey += y * WIDTH;
  for (int x = 0; x < WIDTH; x++) {
    int v = 128 + (grey[x] - around[x]) * EVEN_GAIN;

    grey[x] = CLAMP (v, 0, 255);
    self->dark += grey[x] < 70;
    self->light += grey[x] >= 186;
  }
}

static void
let_go (WalletScanImage *self)
{
  if (!self->sample)
    return;
  gst_video_frame_unmap (&self->map);
  g_clear_pointer (&self->sample, gst_sample_unref);
}

WalletScanImage *
wallet_scan_image_new (void)
{
  WalletScanImage *self = g_new0 (WalletScanImage, 1);

  self->phase = READY;
  return self;
}

gboolean
wallet_scan_image_start (WalletScanImage *self, GstSample *frame, const graphene_rect_t *card, int orientation,
                         gboolean even)
{
  GstVideoInfo info;
  Frame *f = &self->frame;
  gboolean turned = orientation % 180 != 0;

  let_go (self);
  if (!gst_sample_get_caps (frame) || !gst_video_info_from_caps (&info, gst_sample_get_caps (frame))
      || !(GST_VIDEO_INFO_IS_RGB (&info) || GST_VIDEO_INFO_IS_YUV (&info) || GST_VIDEO_INFO_IS_GRAY (&info))
      || GST_VIDEO_INFO_COMP_DEPTH (&info, 0) != 8
      || !gst_video_frame_map (&self->map, &info, gst_sample_get_buffer (frame), GST_MAP_READ))
    return FALSE;
  self->sample = gst_sample_ref (frame);
  f->r = GST_VIDEO_FRAME_COMP_DATA (&self->map, 0);
  f->g = GST_VIDEO_INFO_IS_RGB (&info) ? GST_VIDEO_FRAME_COMP_DATA (&self->map, 1) : f->r;
  f->b = GST_VIDEO_INFO_IS_RGB (&info) ? GST_VIDEO_FRAME_COMP_DATA (&self->map, 2) : f->r;
  f->step = GST_VIDEO_FRAME_COMP_PSTRIDE (&self->map, 0);
  f->stride = GST_VIDEO_FRAME_COMP_STRIDE (&self->map, 0);
  f->width = GST_VIDEO_FRAME_WIDTH (&self->map);
  f->height = GST_VIDEO_FRAME_HEIGHT (&self->map);

  /* the card's rectangle in the upright picture's pixels */
  self->pw = turned ? f->height : f->width;
  self->ph = turned ? f->width : f->height;
  self->left = card->origin.x * self->pw;
  self->top = card->origin.y * self->ph;
  self->scale = card->size.width * self->pw / WIDTH;
  self->height = CLAMP ((int) (card->size.height * self->ph / self->scale), 1, MAX_HEIGHT);
  self->orientation = orientation;
  self->even = even;
  self->light = self->dark = 0;
  self->phase = SAMPLE;
  self->line = 0;
  return TRUE;
}

gboolean
wallet_scan_image_step (WalletScanImage *self)
{
  guint8 *grey = self->pgm + HEAD_ROOM;

  for (int i = 0; i < LINES && self->phase != READY; i++) {
    int y = self->line;

    switch (self->phase) {
    /* two passes of a small box are near a Gaussian: the sensor's noise goes */
    case SAMPLE:       sample_line (self, grey, y); break;
    case SOFTEN:       mean_line (self, grey, self->soft, 1, y); break;
    case SOFTEN_MORE:  mean_line (self, self->soft, grey, 1, y); break;
    case SURROUNDINGS: mean_line (self, grey, self->around, EVEN_REACH, y); break;
    case STRETCH:      stretch_line (self, grey, y); break;
    case INVERT:
      for (int x = 0; x < WIDTH; x++)
        grey[y * WIDTH + x] = 255 - grey[y * WIDTH + x];
      break;
    case READY:        break;
    }
    if (++self->line < self->height)
      continue;
    self->line = 0;
    if (self->phase == SAMPLE)
      let_go (self);
    self->phase = self->phase == SAMPLE && !self->even ? READY : self->phase + 1;
    if (self->phase == INVERT && self->light <= self->dark)
      self->phase = READY;
  }
  return self->phase != READY;
}

GBytes *
wallet_scan_image_get (WalletScanImage *self)
{
  char head[HEAD_ROOM];
  int n = g_snprintf (head, sizeof head, "P5\n%d %d\n255\n", WIDTH, self->height);

  memcpy (self->pgm + HEAD_ROOM - n, head, n);
  return g_bytes_new_static (self->pgm + HEAD_ROOM - n, n + (gsize) WIDTH * self->height);
}
