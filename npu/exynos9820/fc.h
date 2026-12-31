/* SPDX-License-Identifier: GPL-3.0-or-later */
/* fc.h: the constant matrices of the recogniser and of the voice on the NPU. Both files describe one the same way ("fc"): whole numbers of 8 bits,
 * a factor for each output, a bias. They were rounded for the NPU's streams when the file was made */
#ifndef FC_H
#define FC_H
#include <stdint.h>
struct matrix { uint32_t w, mul, bias, k, n; float f; uint32_t wide; };	/* offsets in the file; w: u8 [n/32][k/4][32][4], stored + 128 */
/* matrix `at` bytes from the start of `file` belongs to the NPU; `tag` tells the files apart. raw: the numbers are in `file` (when the pack is made), else only in the pack */
int fc_keep(const void *file, uint32_t at, uint64_t tag, int raw);
/* bytes a[m][lda = k], one step of row i worth row[i] output units: 16-bit results to y, or added to it. 0: not one of ours */
int fc_run(const void *matrix, const int8_t *a, int lda, const float *row, int m, int16_t *y, int ld, int more);
#endif
