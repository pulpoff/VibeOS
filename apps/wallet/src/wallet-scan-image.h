/* The part of a camera frame that shows the card, as tesseract reads it best. */
#ifndef VIBEOS_WALLET_SCAN_IMAGE_H
#define VIBEOS_WALLET_SCAN_IMAGE_H

#include <graphene.h>
#include <gst/gst.h>

/* A picture in the making. Its buffers are made once, and used for one frame after the other. */
typedef struct _WalletScanImage WalletScanImage;

WalletScanImage *wallet_scan_image_new (void);

/* Starts on `card` of the frame (0 to 1 across the picture turned upright, by `orientation` clockwise degrees).
 * `even`: softened, and light and dark evened out over the picture with the ink dark, which reads small print (the
 * date) on a patterned card better; the large number reads better without. FALSE if the frame is of no use. */
gboolean wallet_scan_image_start (WalletScanImage *self, GstSample *frame, const graphene_rect_t *card, int orientation,
                                  gboolean even);

/* A few lines more, well under a millisecond; FALSE when the picture is ready */
gboolean wallet_scan_image_step (WalletScanImage *self);

/* The picture as a PGM file's bytes, in the image's own buffer: good until the next start */
GBytes *wallet_scan_image_get (WalletScanImage *self);

#endif
