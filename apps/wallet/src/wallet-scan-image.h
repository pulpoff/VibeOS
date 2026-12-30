/* The part of a camera frame that shows the card, as tesseract reads it best. */
#ifndef VIBEOS_WALLET_SCAN_IMAGE_H
#define VIBEOS_WALLET_SCAN_IMAGE_H

#include <graphene.h>
#include <gst/gst.h>

/* `card` of the frame (0 to 1 across the picture turned upright, by `orientation` clockwise degrees) in grey, as a
 * PGM file's bytes. `even`: softened, and light and dark evened out over the picture with the ink dark, which reads
 * small print (the date) on a patterned card better; the large number reads better without. NULL if the frame is of
 * no use. */
GBytes *wallet_scan_card_image (GstSample *frame, const graphene_rect_t *card, int orientation, gboolean even);

#endif
