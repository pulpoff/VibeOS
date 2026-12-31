/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fc.h"
#include "nl.h"
#include <stdio.h>
#include <stdlib.h>
static struct { const struct matrix *m; uint64_t key; float *column, *bias; } kept[400]; static int nkept;
static int shape_of(const struct matrix *m)
{
	static const struct { uint32_t k, n; int s; } S[] = { { 1024, 4096, NL_INTO }, { 4096, 1024, NL_BACK }, { 1024, 1024, NL_SQUARE }, { 1024, 2048, NL_TWICE }, { 192, 576, NL_V576 }, { 192, 192, NL_V192 }, { 192, 640, NL_V640 }, { 640, 192, NL_V640B } };
	for (unsigned i = 0; i < sizeof S / sizeof *S; i++) if (S[i].k == m->k && S[i].n == m->n) return S[i].s;
	return -1;
}
int fc_keep(const void *file, uint32_t at, uint64_t tag, int raw)
{
	const uint8_t *b = file; const struct matrix *m = (const struct matrix *)(b + at); const int s = shape_of(m), K = (int)m->k, N = (int)m->n; const uint64_t key = tag << 40 | at;
	if (s < 0 || nkept == 400) { fprintf(stderr, "no shape for a matrix of %d x %d\n", K, N); return -1; }
	if (raw && !nl_has(key)) {
		static int8_t w[4096 * 1024]; const uint8_t *p = b + m->w; for (int n = 0; n < N; n += 32) for (int k = 0; k < K; k += 4) for (int c = 0; c < 32; c++) for (int j = 0; j < 4; j++) w[(size_t)(n + c) * (size_t)K + (size_t)(k + j)] = (int8_t)(*p++ - 128);
		if (nl_add(key, s, w, NULL)) return -1;
	}
	if (!nl_has(key)) { fprintf(stderr, "matrix %u of file %u is not in the pack\n", at, (unsigned)tag); return -1; }
	kept[nkept].m = m; kept[nkept].key = key; kept[nkept].column = malloc(4 * (size_t)N); kept[nkept].bias = malloc(4 * (size_t)N); if (!kept[nkept].column || !kept[nkept].bias) return -1;
	for (int n = 0; n < N; n++) { kept[nkept].column[n] = ((const int16_t *)(b + m->mul))[n] * (1 / 32768.0f); kept[nkept].bias[n] = (float)((const int32_t *)(b + m->bias))[n]; }
	nkept++; return 0;
}
int fc_run(const void *matrix, const int8_t *a, int lda, const float *row, int m, int16_t *y, int ld, int more)
{
	static const float none[4096]; int i = 0; if (!nl_on()) return 0;
	while (i < nkept && (const void *)kept[i].m != matrix) i++;
	if (i == nkept || lda != (int)kept[i].m->k) return 0;
	for (int t = 0; t < m; t += 256) { nl_run(kept[i].key, a + (size_t)t * (size_t)lda, m - t < 256 ? m - t : 256); nl_rows16(y + (size_t)t * (size_t)ld, ld, row + t, kept[i].column, more ? none : kept[i].bias, more); }
	return 1;
}
