/* SPDX-License-Identifier: GPL-3.0-or-later */
/* the DSP program on the Mac: both units as threads, buffers of exactly the sizes the server gives, every address checked */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include "../../engine/llm.h"
#include "../../engine/draft.h"
#include "../../engine/tok.h"
#include "../../server/engine.h"
typedef union { struct { void *pv; uint32_t nLen; } buf; uint64_t h64[2]; } arg;
extern int llm_skel_invoke(uint32_t sc, arg *a);
int qurt_hvx_lock(int x) { return 0; } int qurt_hvx_unlock(void) { return 0; } int HAP_power_request(int a, int b, int c) { return 0; } int HAP_power_set(void *a, void *b) { return 0; }
unsigned long long HAP_perf_get_time_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000ull + t.tv_nsec / 1000; } unsigned long long HAP_perf_get_pcycles(void) { return HAP_perf_get_time_us() * 1190; }
int qurt_mem_cache_clean(uint32_t a, uint32_t b, int c, int d) { return 0; } void *HAP_request_VTCM(unsigned n, unsigned p) { return aligned_alloc(128, (n + 127) & ~127u); }
static struct { const char *n; uint8_t *p; size_t used, all; } R[32]; static int nr;
static void *room(const char *n, size_t used, size_t extra) { R[nr].n = n; R[nr].used = used; R[nr].all = (used + extra + 4095) & ~4095ul; R[nr].p = aligned_alloc(4096, R[nr].all); return R[nr++].p; }
static void look(const char *what, const uint8_t *p, size_t n) { for (int i = 0; i < nr; i++) if (p >= R[i].p && p < R[i].p + R[i].all) { if (p + n > R[i].p + R[i].all) { printf("%s runs %zu bytes past the end of %s\n", what, (size_t)(p + n - R[i].p - R[i].all), R[i].n); fflush(stdout); } return; } static int k; if (k++ < 20) { printf("%s outside every buffer: %p, %zu bytes\n", what, p, n); fflush(stdout); } }
void fetched(const void *p, unsigned n) { look("fetch", p, n); } void touched(const void *p, unsigned n) { if ((uintptr_t)p % 4) printf("odd address\n"); for (int i = 0; i < nr; i++) if ((const uint8_t *)p >= R[i].p && (const uint8_t *)p < R[i].p + R[i].all && (const uint8_t *)p + n > R[i].p + R[i].used + 128) { static int k; if (k++ < 10) printf("kernel reads %zu bytes past the data of %s\n", (size_t)((const uint8_t *)p + n - R[i].p - R[i].used), R[i].n); } }
static struct { uint32_t sc; arg a[24]; int r; } C[2]; static void *go(void *u) { int k = (int)(intptr_t)u; C[k].r = llm_skel_invoke(C[k].sc, C[k].a); return 0; }
static uint32_t *rd(int f, size_t off, size_t n, void *to) { for (size_t g = 0; g < n;) { ssize_t r = pread(f, (char *)to + g, n - g, off + g); if (r <= 0) exit(2); g += r; } return to; }
int main(int c, char **v)
{
	int f = open(v[1], O_RDONLY), g = open(v[2], O_RDONLY), s = open(v[3], O_RDONLY); struct stat st, zs, zd; fstat(f, &st); fstat(g, &zd); fstat(s, &zs);
	const uint8_t *file = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, f, 0); const struct file_head *h = (const void *)file; uint32_t from[PIECES + 1], cut; int np = llm_cut(h, from); void *pc[PIECES];
	for (int i = 0; i < np; i++) { size_t n = from[i + 1] - from[i]; char *nm = malloc(16); sprintf(nm, "piece %d", i); pc[i] = room(nm, n, 4096); rd(f, from[i], n, pc[i]); }
	void *sg = room("signs", zs.st_size, 36864); rd(s, 0, zs.st_size, sg); pread(g, &cut, 4, 16 + 160); void *d1 = room("draft 1", cut, 4096), *d2 = room("draft 2", zd.st_size - cut, 4096), *rm = room("draft room", 8 << 20, 0); rd(g, 0, cut, d1); rd(g, cut, zd.st_size - cut, d2);
	void *work = room("work", (128 << 20) - 4096, 0), *ans = room("answer", 65536 + 8 * E_MIND, 0); const void *tk = file + h->tok; const int32_t *order = (const int32_t *)(file + h->order); static char text[4096]; static int32_t t[2048]; static uint64_t q[20];
	static uint32_t p[2][16]; static int32_t t2[2048]; int bad = 0;
	/* as the server does: read the fixed beginning and keep it, then one question after another from the kept state */
	for (int q_ = 3; q_ < c; q_++) {
		int save = q_ == 3, max = save ? 4 : atoi(v[4]); if (q_ == 4) continue; int32_t *T = q_ & 1 ? t : t2;
		if (save) snprintf(text, sizeof text, "<|startoftext|><|im_start|>system\nYou are Vibe, the assistant of this phone. Answer briefly.<|im_end|>\n"); else snprintf(text, sizeof text, "<|im_start|>user\n%s<|im_end|>\n<|im_start|>assistant\n<think></think>", v[q_]);
		int n = tok_encode(tk, text, strlen(text), 1, T, 2048);
		const int without = !save && getenv("WITHOUT") != NULL;		/* no Latin letters: the table behind the tokens, and not a byte more */
		const int judge = !save && getenv("JUDGE") != NULL, extra = (without ? E_VOCABULARY / 8 : 0) + (judge ? 4 * (E_MIND / 5 + 1) : 0);	/* and is it an order? with the line of ../../server/lines */
		if (judge && !without) { int32_t *own = malloc(4 * n + extra); memcpy(own, T, 4 * n); T = own; int l = open("../../server/lines/order.f32", O_RDONLY); if (read(l, own + n, extra) != extra) return 3; close(l); }
		if (without) {
			int32_t *own = malloc(4 * n + E_VOCABULARY / 8); uint32_t *bits = memset(own + n, 0, E_VOCABULARY / 8); memcpy(own, T, 4 * n); T = own;
			for (int k = 0; k < E_VOCABULARY; k++) { int len; const char *w = tok_text(tk, order, k, &len); int no = !len; for (int j = 0; j < len && *w != '<'; j++) no |= (w[j] | 32) >= 'a' && (w[j] | 32) <= 'z'; bits[k >> 5] |= (uint32_t)no << (k & 31); }
		}
		for (int u = 0; u < 2; u++) { uint32_t w[16] = { n, max, tok_special(tk, "<|im_end|>"), 8192, save ? 2 : 1, 64 << 20, u, 2, 100, 0, 0, 0, 4, tok_special(tk, "<|pad|>"), judge ? 8 | 2 : 0, without ? E_VOCABULARY : 0 }; if (judge) { int32_t act; tok_encode(tk, "<tool_call>", 11, 1, &act, 1); w[9] = act; } memcpy(p[u], w, 64); C[u].a[0].buf.pv = p[u]; C[u].a[1].buf.pv = T; }
		memset(ans, 0xff, 65536); ((int32_t *)ans)[16000] = 0; int e = 2; arg *a = C[0].a; a[e++].buf.pv = work; for (int i = 0; i < np; i++) a[e++].buf.pv = pc[i]; a[e++].buf.pv = sg; a[e++].buf.pv = d1; a[e++].buf.pv = d2; a[e++].buf.pv = rm; C[0].sc = 3u << 24 | (uint32_t)e << 16 | 2 << 8; a[e++].buf.pv = ans; a[e++].buf.pv = q; C[1].sc = 5u << 24 | 2 << 16;
		pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 8 << 20); pthread_t x; pthread_create(&x, &at, go, (void *)1); go(0); pthread_join(x, 0); bad |= C[0].r | C[1].r;
		const int32_t *o = ans; if (!save) { for (int i = 1; i <= o[0] && i < max; i++) { int len; const char *w = tok_text(tk, order, o[i], &len); fwrite(w, 1, len, stdout); } printf("\n[answers %d %d; %d words in %d passes]\n\n", C[0].r, C[1].r, o[0], (int)q[19]); } else printf("kept: %d bytes, answers %d %d\n", o[0], C[0].r, C[1].r);
	}
	return bad;
}
