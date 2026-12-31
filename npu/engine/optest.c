/* SPDX-License-Identifier: GPL-3.0-or-later */
/* optest.c: every hot operation on fixed random numbers; one checksum each.  The portable C, NEON and vector builds must
 * print the same column.  op_check(k, w) needs no library, so it can run on the DSP: w = 1 MB, 128-byte aligned. */
#include "ops.h"
static uint32_t seed;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static uint32_t hash(uint32_t h, const void *p, size_t n) { const uint8_t *b = p; while (n--) h = (h ^ *b++) * 16777619u; return h; }
const char *const op_name[] = { "pack8 + panel_q4", "row_q4", "maxabs_s32, maxabs_s16", "scale_s32_s16", "sumsq_s16", "mulq15, mulr12, mulw", "quant_s16_s8", "swish_s16", "accum_s32", "fir_s16", "rope_s16, rope_row", "scores_block", "softmax, weigh, split_u14", "values_block", "first_look", "dconv_s16", "shift_s32, max_s32", "follow16", "values_four", 0 };

uint32_t op_check(int k, void *w)
{
	uint8_t *b = w;
	int8_t *a = (int8_t *)b, *p8 = a + 65536;		/* 64 KB areas */
	uint8_t *panel = b + 2 * 65536;
	int32_t *o = (int32_t *)(b + 4 * 65536), *g = (int32_t *)(b + 5 * 65536), *z = (int32_t *)(b + 6 * 65536);
	int16_t *x = (int16_t *)(b + 7 * 65536), *y = (int16_t *)(b + 8 * 65536), *t = (int16_t *)(b + 9 * 65536);
	uint32_t h = 2166136261u;

	seed = 12345 + (uint32_t)k;
	for (int it = 0; it < 6; it++) {
		static const int rows[] = { 1, 8, 5, 16, 4, 11 };
		const int R = rows[it], n = 128 << it % 5;
		for (int i = 0; i < 65536; i++) { a[i] = (int8_t)rnd(); if (a[i] == -128) a[i] = 127; if (it == 3) a[i] = a[i] < 0 ? -127 : 127; panel[i] = (uint8_t)rnd(); }
		for (int i = 0; i < 16384; i++) z[i] = (int32_t)rnd() >> (it * 3);
		for (int i = 0; i < 32768; i++) x[i] = (int16_t)((int16_t)rnd() >> it);
		for (int i = 0; i < 256; i++) { t[i] = (int16_t)(i * 128); t[i + 256] = 127; }
		switch (k) {
		case 0:
			for (int i = 0; i < 32; i++) ((uint32_t *)panel)[i] &= 65535;
			for (int i = 128; i < 128 + 2048; i++) if ((int8_t)panel[i] == -128) panel[i] = 127;
			for (int r = 0; r < R; r++) group_sums(a + r * 2048, 2048, g + r * 64);
			pack8(a, 2048, R, 2048, p8); panel_q4(p8, g, R, 2048, panel, o, 32);
			h = hash(hash(h, p8, (size_t)(R + 7) / 8 * 8 * 2048), o, (size_t)R * 128); break;
		case 1: row_q4(a, panel, 64, o); h = hash(h, o, 256); break;
		case 2: o[0] = (int32_t)maxabs_s32(z, n); o[1] = maxabs_s16(x, n); h = hash(h, o, 8); break;
		case 3: scale_s32_s16(z, y, n, it - 3, 32768 + (rnd() & 32767)); h = hash(h, y, 2 * (size_t)n); break;
		case 4: o[0] = (int32_t)sumsq_s16(x, n); h = hash(h, o, 4); break;
		case 5: mulq15_s16(x, x + 4096, y, n); h = hash(h, y, 2 * (size_t)n); mulr12_s16(x, x + 4096, y, n); h = hash(h, y, 2 * (size_t)n); mulw_s16(x, x + 4096, o, n); h = hash(h, o, 4 * (size_t)n); break;
		case 6: { int Q, mx = maxabs_s16(x, n), e = split15(127.0f * rcp((float)(mx < 256 ? 256 : mx)), &Q); o[0] = quant_s16_s8(x, n, Q, e - 15, p8); h = hash(hash(h, o, 4), p8, (size_t)n); break; }
		case 7: swish_s16(x, n, it % 3, t, y); h = hash(h, y, 2 * (size_t)n); break;
		case 8: for (int i = 0; i < n; i++) z[i] >>= 2; accum_s32(z, x, n, 16384 + (int)(rnd() & 16383), 1 + it * 4); h = hash(h, z, 4 * (size_t)n); break;
		case 9: { const int16_t *q[7]; uint16_t m[7]; for (int j = 0; j < 7; j++) { q[j] = x + 2048 * j; m[j] = (uint16_t)rnd(); } for (int i = 0; i < 7 * 2048; i++) x[16384 + i] >>= 3; fir_s16(q, x + 16384, m, o, 2048); h = hash(h, o, 8192); break; }
		case 10: for (int i = 0; i < 1024; i++) x[i] >>= 1; rope_s16(x, x + 128, y); rope_row(x + 256, x + 384, y + 128); h = hash(h, y, 512); break;
		case 11: { int m = R > 8 ? 8 : R; for (int r = 0; r < m; r++) { g[r] = 0; for (int i = 0; i < 128; i++) g[r] += a[r * 128 + i]; } for (int i = 0; i < 4096; i++) if (!panel[i]) panel[i] = 1; scores_block(a, g, m, panel, (const uint16_t *)x, o); h = hash(h, o, (size_t)m * 128); break; }
		case 12: { uint32_t mx, r[4]; for (int i = 0; i < 257; i++) t[i] = (int16_t)(32767 >> (i >> 4)); for (int i = 0; i < n; i++) z[i] >>= 8 - it;
			r[0] = softmax_s16(z, n, it, 20000 + it * 5000, t, y); r[1] = weigh_s16(y, (const uint16_t *)x, (uint16_t *)y + 8192, n, &mx); r[2] = mx; r[3] = split_u14((const uint16_t *)y + 8192, n, 40000, 17, p8, p8 + 8192);
			h = hash(hash(hash(hash(hash(h, r, 16), y, 2 * (size_t)n), y + 8192, 2 * (size_t)n), p8, (size_t)n), p8 + 8192, (size_t)n); break; }
		case 15: { int f[4] = { (int)(rnd() & 16383), (int)(rnd() & 16383), (int)(rnd() & 16383), (int)(rnd() & 16383) }; dconv_s16(x, it & 1 ? x + 4096 : 0, x + 8192, x + 16384, f, o, 2048); h = hash(h, o, 8192); break; }
		case 18: { int32_t *q[4] = { o, o + 64, o + 128, o + 32 }; for (int i = 0; i < 160; i++) o[i] = z[i]; for (int i = 0; i < 4096; i++) p8[i] = a[i] & 127; weave(p8, p8 + 2048, 512, 128 * (1 + it % 4), p8 + 4096); values_four(p8 + 4096, 32 * (1 + it), panel, q); h = hash(h, o, 640); break; }
		case 16: o[0] = max_s32(z, 256); shift_s32(z, 2048, it + 1); h = hash(hash(h, o, 4), z, 8192); break;
		case 17: { int32_t id[16]; for (int i = 0; i < 16; i++) id[i] = (int32_t)(rnd() & 127); follow16(a, x, (const int8_t *)panel, id, o); h = hash(h, o, 64); break; }
		case 14: if (it > 1) break; for (int i = 0; i < 256; i++) ((uint16_t *)x)[i] = (uint16_t)rnd(); first_look(a, panel, (const uint16_t *)x, 2, o); h = hash(h, o, 256); break;
		case 13: { uint32_t s = 0; for (int i = 0; i < n; i++) { p8[i] = a[i] & 127; p8[i + 8192] = (int8_t)panel[i] & 127; s += (uint32_t)(p8[i] * 128 + p8[i + 8192]); } for (int i = 0; i < n * 32; i++) if (!panel[i]) panel[i] = 1; values_block(p8, p8 + 8192, s, n, panel, o); h = hash(h, o, 128); break; }
		}
	}
	return h;
}
#ifndef __hexagon__
#include <stdio.h>
#include <stdalign.h>
int main(void)
{
	static alignas(128) uint8_t w[1 << 20];
	for (int k = 0; op_name[k]; k++) printf("%08x %s\n", op_check(k, w), op_name[k]);
	return 0;
}
#endif
