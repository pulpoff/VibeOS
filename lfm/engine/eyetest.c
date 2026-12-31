/* SPDX-License-Identifier: GPL-3.0-or-later */
/* eyetest.c: a BMP picture (sides multiples of 32) through the eye on a computer: eyetest eye.bin picture.bmp out.f32 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include "eye.h"
int main(int c, char **v)
{
	int f = open(v[1], O_RDONLY); struct stat st; fstat(f, &st); const void *file = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, f, 0);
	FILE *g = fopen(v[2], "rb"); static uint8_t d[1 << 24]; size_t n = fread(d, 1, sizeof d, g); (void)n; (void)c;
	int o = *(int *)(d + 10), W = *(int *)(d + 18), H = *(int *)(d + 22), up = H > 0, b = *(uint16_t *)(d + 28) / 8, line = (W * b + 3) / 4 * 4; if (!up) H = -H;
	int h = H / 16, w = W / 16; int8_t *px = aligned_alloc(128, (size_t)h * w * 768), *p = px; int32_t *rows = aligned_alloc(128, (size_t)h * w / 4 * 8192);
	for (int by = 0; by < h; by += 2) for (int bx = 0; bx < w; bx += 2) for (int q = 0; q < 4; q++) for (int k = 0; k < 3; k++) for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
		int Y = (by + q / 2) * 16 + y, X = (bx + q % 2) * 16 + x; *p++ = (int8_t)(d[o + (size_t)(up ? H - 1 - Y : Y) * line + X * b + 2 - k] - 128); }
	void *work = aligned_alloc(4096, (eye_size() + 4095) & ~4095ul); struct timespec a, z; clock_gettime(CLOCK_MONOTONIC, &a);
	eye *e = eye_open(work, file, NULL, h, w, 1); eye_look(e, px, rows, 0); clock_gettime(CLOCK_MONOTONIC, &z);
	float *out = malloc((size_t)h * w / 4 * 8192); for (int i = 0; i < h * w / 4 * 2048; i++) out[i] = rows[i] / 1048576.0f;
	g = fopen(v[3], "wb"); fwrite(out, 8192, h * w / 4, g); fclose(g); printf("%d x %d patches, work %.1f MB, %.2f s\n", h, w, eye_size() / 1e6, z.tv_sec - a.tv_sec + (z.tv_nsec - a.tv_nsec) / 1e9);
	if (c > 4) { int hw[32] = { h, w }; g = fopen(v[4], "wb"); fwrite(hw, 1, 128, g); fwrite(px, 768, h * w, g); fclose(g); g = fopen(v[5], "wb"); fwrite(rows, 8192, h * w / 4, g); fclose(g); }
	return 0;
}
