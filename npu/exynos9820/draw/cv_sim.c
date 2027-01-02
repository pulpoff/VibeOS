/* cv_sim.c: cv.h without the chip: the same numbers, bit for bit, on any ARM computer. The cut into tiles is cv.c's */
#include "cv.h"
#include <arm_neon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#define SIM 1
static const int8_t *W[512]; static int LD[512], nw; static struct cv *now_;
int8_t *cv_in; const uint8_t *cv_out; static uint8_t *out_;
double cv_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
enum { TOP = 0x3ff00, MASK = 2048 }; static int up(int n, int a) { return (n + a - 1) / a * a; } typedef uint32_t u32;
#include "plan.h"
int cv_start(const char *r, unsigned long p, unsigned long in, unsigned long out) { (void)r; (void)p; cv_in = mmap(NULL, in, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0); cv_out = out_ = mmap(NULL, out, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0); return 0; }
int cv_weights(struct cv *c, const int8_t *w, int ld) { W[nw] = w; LD[nw] = ld; c->w = (u32)nw++; return 0; }
static uint8_t *live_[512]; static int8_t *dense_[512];
uint8_t *cv_stream(const struct cv *c, int n, int b) { return live_[c->w] + ((size_t)n * 4 + (size_t)b) * (size_t)c->S1; }
int cv_live(struct cv *c) { c->w = (u32)nw; LD[nw] = c->C; W[nw] = dense_[nw] = malloc((size_t)c->N * (size_t)c->C); live_[nw] = mmap(NULL, (size_t)c->N * 4 * (size_t)c->S1, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0); nw++; return 0; }
int cv_done(struct cv *c, int n) { (void)c; (void)n; return 0; }
void cv_go(struct cv *c)
{
	if (live_[c->w]) { static int8_t back[256]; if (!back[cv_code(1)]) for (int v = -64; v < 64; v++) back[cv_code(v)] = (int8_t)v; for (int n = 0; n < c->N; n++) for (int q = 0; q < c->C; q++) dense_[c->w][(size_t)n * (size_t)c->C + (size_t)q] = back[cv_stream(c, n, q % 4)[q / 4]]; }
	now_ = c; const int kk = c->k * c->k, deep = c->C * kk, iw = 4 * c->cw, ih = 4 * c->ch; static int8_t *flat, *col; static size_t room; const size_t need = (size_t)(c->C * iw * ih) + 64;
	if (room < need) { free(flat); free(col); room = need; flat = malloc(room); col = malloc((size_t)16 << 20); }
	for (int t = 0; t < c->ntx * c->nty; t++) {
		const int8_t *in = cv_in + c->in + (size_t)t * c->tin; uint8_t *o = out_ + c->out + (size_t)t * c->tout;
		for (int q = 0; q < c->C; q++) for (int y = 0; y < c->ch; y++) for (int x = 0; x < c->cw; x++) for (int p = 0; p < 4; p++) memcpy(flat + ((size_t)q * (size_t)ih + (size_t)(4 * y + p)) * (size_t)iw + 4 * x, in + (size_t)(q % 4) * (c->tin / 4) + ((size_t)(q / 4) * (size_t)(c->ch * c->cw) + (size_t)(y * c->cw + x)) * 16 + 4 * p, 4);
		for (int y = 0; y < c->th; y++) for (int x0 = 0; x0 < c->tw; x0 += 16) {
			const int nx = c->tw - x0 < 16 ? c->tw - x0 : 16;
			for (int q = 0; q < c->C; q++) for (int j = 0; j < kk; j++) { const int8_t *s = flat + ((size_t)q * (size_t)ih + (size_t)(y + j / c->k)) * (size_t)iw + x0 + j % c->k; for (int x = 0; x < nx; x++) col[x * up(deep, 16) + q * kk + j] = s[x]; }
			for (int n = 0; n < c->N; n++) { const int8_t *w = W[c->w] + (size_t)n * (size_t)(LD[c->w] * kk); uint8_t *to = o + (size_t)(n % 4) * (c->tout / 4) + ((size_t)(n / 4) * (size_t)(c->th / 4 * (c->tw / 4)) + (size_t)(y / 4 * (c->tw / 4))) * 32 + y % 4 * 4;
				for (int x = 0; x < nx; x++) { int32x4_t a = vdupq_n_s32(0), b = a; int i = 0; const int8_t *v = col + x * up(deep, 16); for (; i + 32 <= deep; i += 32) { a = vdotq_s32(a, vld1q_s8(w + i), vld1q_s8(v + i)); b = vdotq_s32(b, vld1q_s8(w + i + 16), vld1q_s8(v + i + 16)); } int32_t s = vaddvq_s32(vaddq_s32(a, b)); for (; i < deep; i++) s += w[i] * v[i];
					int32_t e = (abs(s) + (1 << c->sh >> 1)) >> c->sh; if (s < 0) e = -e; if (e > 32767) e = 32767; if (e < -32768) e = -32768; uint8_t *d = to + (x0 + x) / 4 * 32 + (x0 + x) % 4; d[0] = (uint8_t)e; d[16] = (uint8_t)(e >> 8); } }
		}
	}
}
int cv_ready(struct cv *c) { return c->ntx * c->nty; }
void cv_flush(const void *p, size_t n) { (void)p; (void)n; }
double cv_wait(struct cv *c) { (void)c; return c->best; }
void cv_stop(void) {}
int cv_save(const char *p) { (void)p; return 0; }
int cv_load(const char *p, struct cv *c, int n) { (void)p; (void)c; (void)n; return -1; }
