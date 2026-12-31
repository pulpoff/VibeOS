/* SPDX-License-Identifier: GPL-3.0-or-later */
/* eye.h: LFM3-VL's vision encoder in integers: patches of 16 x 16 pixels in, one row of the language model per 32 x 32 pixels out */
#ifndef EYE_H
#define EYE_H
#include <stddef.h>
#include <stdint.h>
enum { EYE_L = 14, EYE_PARTS = 7 + EYE_L * 9 + 6, EYE_MAX = 1280, EYE_CUT = 7 + 7 * 9 };	/* EYE_CUT: the file is given in two pieces, the second begins with the eighth layer */
struct eye_head { char magic[4]; uint32_t parts, end, conv, at[EYE_PARTS]; float f[EYE_PARTS]; };
typedef struct eye eye;
size_t eye_size(void);
/* h, w: patches down and across, both even, h * w <= EYE_MAX */
eye *eye_open(void *work, const void *file, const void *file2, int h, int w, int units);
/* px: h * w rows of 768: colour, line, column, each value - 128; the four patches of every 2 x 2 block follow each other.
 * rows: h * w / 4 rows of 2048, 2^20 is one.  Every unit calls it */
void eye_look(eye *e, const int8_t *px, int32_t *rows, int u);
#endif
