/* SPDX-License-Identifier: GPL-3.0-or-later */
/* signs.c: makes the one-bit first look at the output table from the weights file: signs FILE OUT.
 * For blocks of 128 tokens: 256 vectors of 128 bytes; vector k holds, for token c in byte c, the signs of inputs 8k..8k+3 (bits 0-3, 1 = positive)
 * and 8k+4..8k+7 (bits 4-7).  Behind all blocks: a factor for every token (u16, its mean size of a weight, the largest one = 65535). */
#include "llm.h"
#include "ops.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
int main(int c, char **v)
{
	struct stat st; int f = open(v[1], O_RDONLY); if (c < 3 || f < 0 || fstat(f, &st)) return 1;
	const uint8_t *b = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, f, 0); const struct file_head *h = (const void *)b;
	const int T = h->panels * 32, B = (T + 127) / 128; uint8_t *o = calloc(B, 32768); float *m = calloc(B * 128, 4), top = 0; uint16_t *u = calloc(B * 128, 2);
	for (int t = 0; t < T; t++) {
		const uint8_t *p = b + h->head + (uint64_t)(t / 32) * PANEL_BYTES(H), *q = p + 128 + H, *lo = b + h->lo + (uint64_t)t * (H / 2); const int n = t % 32; double s = 0;
		for (int i = 0; i < H; i++) {
			int a = q[i / 8 * 128 + n * 4 + i % 4], w = lo[i / 8 * 4 + i % 4], g = ((const int8_t *)p)[128 + 128 * (i / 32 / 4) + 64 * (i / 32 % 4 / 2) + 2 * n + i / 32 % 2];
			a = (i % 8 < 4 ? (a & 15) * 16 + (w & 15) : (a >> 4) * 16 + (w >> 4)) - 136; a *= g; s += abs(a); if (a > 0) o[(size_t)(t / 128) * 32768 + i / 8 * 128 + t % 128] |= 1 << i % 8;
		}
		m[t] = (float)(s * ((const uint32_t *)p)[n]); if (t < (int)h->vocab && m[t] > top) top = m[t];
	}
	for (int t = 0; t < T; t++) { float x = m[t] / top * 65535; u[t] = t >= (int)h->vocab ? 0 : x > 65535 ? 65535 : (uint16_t)x; }
	FILE *z = fopen(v[2], "wb"); fwrite(o, 32768, B, z); fwrite(u, 2, B * 128, z); fclose(z); printf("%d tokens, %.1f MB\n", T, B * (32768 + 256) / 1e6); return 0;
}
