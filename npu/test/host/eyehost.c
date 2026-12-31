/* SPDX-License-Identifier: GPL-3.0-or-later */
/* the DSP's eye on a computer, both units, against the plain one */
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "../../engine/eye.h"
typedef union { struct { void *pv; uint32_t nLen; } buf; uint64_t h64[2]; } arg; extern int llm_skel_invoke(uint32_t sc, arg *a);
int qurt_hvx_lock(int x) { return 0; } int qurt_hvx_unlock(void) { return 0; } int HAP_power_request(int a, int b, int c) { return 0; } int HAP_power_set(void *a, void *b) { return 0; }
unsigned long long HAP_perf_get_time_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000ull + t.tv_nsec / 1000; } unsigned long long HAP_perf_get_pcycles(void) { return HAP_perf_get_time_us() * 1190; }
int qurt_mem_cache_clean(uint32_t a, uint32_t b, int c, int d) { return 0; } void *HAP_request_VTCM(unsigned n, unsigned p) { return aligned_alloc(128, (n + 127) & ~127u); }
void fetched(const void *p, unsigned n) { } void touched(const void *p, unsigned n) { }
static struct { uint32_t sc; arg a[8]; int r; } C[2]; static void *go(void *u) { int k = (int)(intptr_t)u; C[k].r = llm_skel_invoke(C[k].sc, C[k].a); return 0; }
static void *rd(const char *n, size_t off, size_t len) { int f = open(n, O_RDONLY); struct stat st; fstat(f, &st); if (!len) len = st.st_size - off; void *p = aligned_alloc(4096, (len + 8191) & ~4095ul); pread(f, p, len, off); close(f); return p; }
int main(int c, char **v)
{
	struct eye_head *h = rd(v[1], 0, 4096); uint32_t cut = h->at[EYE_CUT]; int *hw = rd(v[2], 0, 128); int n = hw[0] * hw[1]; static uint32_t p[2][16]; static uint64_t q[8]; void *rows = aligned_alloc(4096, n / 4 * 8192); const int32_t *want = rd(v[3], 0, 0);
	for (int u = 0; u < 2; u++) { p[u][0] = hw[0]; p[u][1] = hw[1]; p[u][2] = u; p[u][3] = 2; C[u].a[0].buf.pv = p[u]; }
	C[0].a[1].buf.pv = rd(v[2], 128, 0); C[0].a[2].buf.pv = rd(v[1], 0, cut); C[0].a[3].buf.pv = rd(v[1], cut, 0); C[0].a[4].buf.pv = aligned_alloc(4096, 32 << 20); C[0].a[5].buf.pv = rows; C[0].a[6].buf.pv = q; C[0].sc = 6u << 24 | 5 << 16 | 2 << 8; C[1].sc = 9u << 24 | 1 << 16;
	pthread_t x; pthread_create(&x, 0, go, (void *)1); go(0); pthread_join(x, 0); size_t bad = 0, first = 0; for (size_t i = 0; i < (size_t)n / 4 * 2048; i++) if (want[i] != ((int32_t *)rows)[i]) { if (!bad++) first = i; }
	printf("answers %d %d; %zu of %d numbers differ, first in row %zu\n", C[0].r, C[1].r, bad, n / 4 * 2048, first / 2048); return bad != 0;
}
