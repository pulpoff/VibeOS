/* SPDX-License-Identifier: GPL-3.0-or-later */
/* draw.c: a picture of 512 x 512 from a sentence: SDXS-512 (one step). All products with constant weights go to the neural processor (cv.h); norms, activations, attention here.
 * A map is [channel][y][x] in 16-bit floats; tokens are maps too (32 x 32, 16 x 16; the text 20 x 4) */
#define _GNU_SOURCE
#include "cv.h"
#include "clip.h"
#include "png.h"
#include <arm_neon.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
typedef __fp16 f16; typedef float16x8_t v8; typedef float32x4_t v4;
struct prod { char name[96]; int32_t W, H, C, N, k, stride, sh, rk, S1, parts, C0, how; uint64_t w, unit, scale, bias, src, pin; uint16_t pout[4]; float nz, none; };	/* C0 different inputs; the others are some of them once more (src). how 1: the map is doubled on the way: results in four quarters, for the even and
	 * odd lines and columns; 2: halved: the inputs in four quarters */
struct tab { char name[96]; uint64_t at, n; };
static const uint8_t *F; static const struct prod *P; static const struct tab *Tb; static int np_, nt_; static struct cv cvs[512]; static int first[300], ncv;
static int far_n; static double t_far, t_npu, t_give, t_take, t_att, t_norm; static long macs;
static const struct prod *find(const char *n) { for (int i = 0; i < np_; i++) if (!strcmp(P[i].name, n)) return P + i; fprintf(stderr, "no product %s\n", n); exit(1); }
static const float *tab(const char *n) { for (int i = 0; i < nt_; i++) if (!strcmp(Tb[i].name, n)) return (const float *)(F + Tb[i].at); fprintf(stderr, "no table %s\n", n); exit(1); }
static const char *cat(const char *a, const char *b) { static char s[8][128]; static int i; char *o = s[i++ & 7]; snprintf(o, 128, "%s%s", a, b); return o; }
/* memory for maps: a stack, emptied after each part of the work */
static uint8_t *arena; static size_t used, high; enum { ARENA = 160 << 20 };
/* the second process, on the other big core: it has the same memory at the same places (forked after all of it is mapped) and does the second half of what it is given */
#include <signal.h>
#if defined(__linux__)
#include <sched.h>
#include <sys/prctl.h>
static void own_core(int c) { cpu_set_t s; CPU_ZERO(&s); CPU_SET(c, &s); sched_setaffinity(0, sizeof s, &s); }
#else
static void own_core(int c) { (void)c; }
#endif
struct job { _Atomic uint32_t ask, answer; void (*f)(const void *, int, int); uint8_t arg[512]; }; static struct job *J; static int parts_ = 1;
static inline void breathe(void) { __asm__ volatile("yield"); }
static void both_(void (*f)(const void *, int, int), const void *arg, size_t n)
{
	if (parts_ < 2) { f(arg, 0, 1); return; }
	memcpy(J->arg, arg, n); J->f = f; const uint32_t s = J->ask + 1; J->ask = s; f(arg, 0, 2); while (J->answer != s) breathe();
}
#define both(f, a) both_(f, &(a), sizeof(a))
static void second(void)
{
	J = mmap(NULL, sizeof *J, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0); const pid_t me = getpid(); if (fork()) { parts_ = 2; own_core(6); return; }
#if defined(__linux__)
	prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
	own_core(7); for (uint32_t s = 0;;) { uint32_t idle = 0; while (J->ask == s) { breathe(); if (++idle > 20000) { usleep(200); if (getppid() != me) _exit(0); } } s = J->ask; J->f(J->arg, 1, 2); J->answer = s; }
}
static f16 *room(size_t n) { f16 *p = (f16 *)(arena + used); used += (n * 2 + 127) & ~(size_t)127; if (used > high) high = used; if (used > ARENA) { fprintf(stderr, "too little room\n"); exit(1); } return p; }

/* ---- functions of eight numbers */
static inline v8 rexp(v8 x)			/* e^x, -9.7 < x < 10 */
{
	v8 t = vmulq_n_f16(x, (f16)1.4427f); t = vminnmq_f16(vmaxnmq_f16(t, vdupq_n_f16(-14)), vdupq_n_f16(15)); const v8 n = vrndnq_f16(t), f = vsubq_f16(t, n);
	v8 p = vfmaq_f16(vdupq_n_f16((f16).2402f), f, vdupq_n_f16((f16).0558f)); p = vfmaq_f16(vdupq_n_f16((f16).6931f), p, f); p = vfmaq_f16(vdupq_n_f16(1), p, f); return vreinterpretq_f16_s16(vaddq_s16(vreinterpretq_s16_f16(p), vshlq_n_s16(vcvtq_s16_f16(n), 10)));
}
static inline v8 inv(v8 x) { v8 r = vrecpeq_f16(x); return vmulq_f16(r, vrecpsq_f16(x, r)); }
static inline v8 silu(v8 x) { return vmulq_f16(x, inv(vaddq_f16(vdupq_n_f16(1), rexp(vnegq_f16(x))))); }
static inline v8 quick(v8 x) { return vmulq_f16(x, inv(vaddq_f16(vdupq_n_f16(1), rexp(vmulq_n_f16(x, (f16)-1.702f))))); }
static inline v8 gelu(v8 x)			/* x * normal distribution (Abramowitz 7.1.26) */
{
	const v8 a = vminnmq_f16(vabsq_f16(x), vdupq_n_f16(4)), t = inv(vfmaq_f16(vdupq_n_f16(1), a, vdupq_n_f16((f16).23164f))); v8 p = vfmaq_f16(vdupq_n_f16((f16)-.7265760f), t, vdupq_n_f16((f16).5307027f)); p = vfmaq_f16(vdupq_n_f16((f16).7107069f), p, t); p = vfmaq_f16(vdupq_n_f16((f16)-.1422484f), p, t); p = vfmaq_f16(vdupq_n_f16((f16).1274148f), p, t);
	const v8 low = vmulq_f16(vmulq_f16(p, t), rexp(vmulq_n_f16(vmulq_f16(a, a), (f16)-.5f))), phi = vbslq_f16(vcltzq_f16(x), low, vsubq_f16(vdupq_n_f16(1), low)); return vmulq_f16(x, phi);
}
enum act { PLAIN, SILU, RELU };
/* ---- to and from the processor */
struct norm { const float *w, *b; float eps; int groups; };	/* groups 0: over the channels of every place (layer norm) */
static int8_t line[544 * 528 + 64] __attribute__((aligned(64))); static f16 wide[512 * 512 + 16] __attribute__((aligned(64)));
/* input of product p: x (two maps behind each other where x2), normed, the function, twice as large where `up`, in whole numbers of 8 bits at their places in the tiles */
struct garg { const struct prod *p; const f16 *x, *x2; int C1; struct norm nm; int has; enum act act; float *sums; f16 *fa; int t0, t1; };	/* t0..t1: lines of tiles */
static inline const f16 *chan(const struct garg *g, int q, int n) { return q < g->C1 ? g->x + (size_t)q * (size_t)n : g->x2 + (size_t)(q - g->C1) * (size_t)n; }
static void give_sums(const void *v, int part, int parts)	/* for the layer norm: sum and sum of squares of every place over half of the channels */
{
	const struct garg *g = v; const int n = g->p->W * g->p->H, C = g->p->C0; float *s1 = g->sums + 2048 * part, *s2 = s1 + 1024; memset(s1, 0, 8192);
	for (int q = C * part / parts; q < C * (part + 1) / parts; q++) { const f16 *a = chan(g, q, n); for (int i = 0; i < n; i += 4) { const v4 x = vcvt_f32_f16(vld1_f16(a + i)); vst1q_f32(s1 + i, vaddq_f32(vld1q_f32(s1 + i), x)); vst1q_f32(s2 + i, vfmaq_f32(vld1q_f32(s2 + i), x, x)); } }
}
static void give_part(const void *v, int part, int parts)
{
	const struct garg *g = v; const struct prod *p = g->p; const struct cv *c = cvs + first[p - P]; const enum act act = g->act; const int two = p->how == 2, W = p->W, H = p->H, sw = two ? 2 * W : W, sh = two ? 2 * H : H, n = sw * sh, b = two ? 0 : p->k / 2, Cp = p->C / p->parts, lines = ((two ? 2 * W : W + 2 * b) + 15) & ~15, nq = two ? p->C0 / 4 : p->C0, groups = g->has ? g->nm.groups : 0, ln = g->has && !groups, step = groups ? nq / groups : 1, units_ = nq / step; static int8_t small[40 * 80]; if (two && (W + 2 > 80 || (size_t)((H + 2) * lines) > sizeof small)) abort(); if (two) memset(small, 0, sizeof small);
	const float *scale = (const float *)(F + p->scale); float mean = 0, r_ = 1; const f16 *fa = g->fa, *fb = g->fa + 1024; if (b) memset(line, 0, (size_t)lines * (size_t)(H + 2));
	const int y0 = two || !g->t0 ? 0 : g->t0 * c->th - b, y1 = two || g->t1 == c->nty ? sh : g->t1 * c->th + b;	/* the lines these tiles see */
	for (int q = units_ * part / parts * step; q < units_ * (part + 1) / parts * step; q++) {
		const f16 *a = chan(g, q, n);
		if (groups && q % step == 0) {
			double s1 = 0, s2 = 0;
			for (int j = q; j < q + step; j++) { const f16 *z = chan(g, j, n); v4 a1 = vdupq_n_f32(0), a2 = a1, b1 = a1, b2 = a1; for (int i = 0; i < n; i += 8) { const v8 x = vld1q_f16(z + i); const v4 l = vcvt_f32_f16(vget_low_f16(x)), h = vcvt_high_f32_f16(x); a1 = vaddq_f32(a1, l); b1 = vaddq_f32(b1, h); a2 = vfmaq_f32(a2, l, l); b2 = vfmaq_f32(b2, h, h); } s1 += vaddvq_f32(vaddq_f32(a1, b1)); s2 += vaddvq_f32(vaddq_f32(a2, b2)); }
			const double cnt = (double)step * n; mean = (float)(s1 / cnt); r_ = (float)(1 / sqrt(s2 / cnt - (s1 / cnt) * (s1 / cnt) + g->nm.eps));
		}
		const float gw = (g->has ? g->nm.w[q] : 1) * (groups ? r_ : 1), gb = (g->has ? g->nm.b[q] : 0) - (groups ? mean * gw : 0), f0 = act == PLAIN ? scale[q] : 1; const v8 sc = vdupq_n_f16((f16)scale[q]), m1 = vdupq_n_f16((f16)(gw * f0)), a1 = vdupq_n_f16((f16)(gb * f0)), zero = vdupq_n_f16(0);
		int8_t *l0 = line + (size_t)b * (size_t)lines + b, *s8 = l0; const int ls = lines;
		for (int y = y0; y < y1; y++) { const f16 *r = a + y * sw; int8_t *d = s8 + (size_t)y * (size_t)ls; int i = 0;
			#define EIGHT(LOAD) v8 v_ = LOAD(r + i); if (ln) { const int j = y * sw + i; v_ = vfmaq_f16(LOAD(fb + j), v_, LOAD(fa + j)); } v_ = vfmaq_f16(a1, v_, m1); if (act == SILU) v_ = vmulq_f16(silu(v_), sc); else if (act == RELU) v_ = vmulq_f16(vmaxnmq_f16(v_, zero), sc); const int8x8_t e = vmax_s8(vqmovn_s16(vcvtnq_s16_f16(v_)), vdup_n_s8(-127));
			for (; i + 8 <= sw; i += 8) { EIGHT(vld1q_f16) vst1_s8(d + i, e); }
			#define FOUR(p_) vcombine_f16(vld1_f16(p_), vdup_n_f16(0))
			if (i < sw) { EIGHT(FOUR) vst1_lane_s32((int32_t *)(void *)(d + i), vreinterpret_s32_s8(e), 0); } }
		for (int ph = 0; ph < (p->how == 2 ? 4 : 1); ph++) { const int q4 = q + ph * nq; const int8_t *lines0 = line; if (p->how == 2) { lines0 = small; for (int y = 0; y < H; y++) { const int8_t *s = line + (2 * y + ph / 2) * lines; int8_t *d = small + (y + 1) * lines + 1; for (int i = 0; i < W; i += 8) { const int8x8x2_t e = vld2_s8(s + 2 * i); vst1_s8(d + i, e.val[ph % 2]); } } }
		const struct cv *k = c + q4 / Cp; const int qq = q4 % Cp; int8_t *t0_ = cv_in + k->in + (size_t)(qq % 4) * (k->tin / 4) + (size_t)(qq / 4) * (size_t)(k->cw * k->ch) * 16;
		for (int ty = g->t0; ty < g->t1; ty++) for (int tx = 0; tx < k->ntx; tx++) { int8_t *o = t0_ + (size_t)(ty * k->ntx + tx) * k->tin, *const o_ = o; const int8_t *s = lines0 + (size_t)(ty * k->th) * (size_t)lines + tx * k->tw;
			for (int cy = 0; cy < k->ch; cy++, s += 4 * lines) { int cx = 0; for (; cx + 4 <= k->cw; cx += 4, o += 64) { uint32x4x4_t z; for (int j = 0; j < 4; j++) z.val[j] = vreinterpretq_u32_s8(vld1q_s8(s + j * lines + 4 * cx)); vst4q_u32((uint32_t *)(void *)o, z); } for (; cx < k->cw; cx++, o += 16) for (int j = 0; j < 4; j++) memcpy(o + 4 * j, s + j * lines + 4 * cx, 4); } cv_flush(o_, (size_t)(o - o_)); } }
	}
}
static void give_again(const void *v, int part, int parts)	/* the channels that go in more than once */
{
	const struct garg *g = v; const struct prod *p = g->p; const struct cv *c = cvs + first[p - P]; const int32_t *src = (const int32_t *)(F + p->src); const int Cp = p->C / p->parts, m = p->C - p->C0;
	for (int q = p->C0 + m * part / parts; q < p->C0 + m * (part + 1) / parts; q++) { const struct cv *k = c + q / Cp, *j = c + src[q] / Cp; const int qq = q % Cp, jj = src[q] % Cp; const size_t pl = (size_t)(k->cw * k->ch) * 16;
		for (int t = g->t0 * k->ntx; t < g->t1 * k->ntx; t++) { int8_t *o = cv_in + k->in + (size_t)t * k->tin + (size_t)(qq % 4) * (k->tin / 4) + (size_t)(qq / 4) * pl; memcpy(o, cv_in + j->in + (size_t)t * j->tin + (size_t)(jj % 4) * (j->tin / 4) + (size_t)(jj / 4) * pl, pl); cv_flush(o, pl); } }
}
static void give(const struct prod *p, const f16 *x, const f16 *x2, int C1, const struct norm *nm, enum act act)
{
	const double t0 = cv_now(); const size_t back = used; struct garg g = { .p = p, .x = x, .x2 = x2, .C1 = C1, .has = nm != NULL, .act = act, .t1 = cvs[first[p - P]].nty }; if (nm) g.nm = *nm;
	if (nm && !nm->groups) { const int n = p->W * p->H; g.sums = (float *)(void *)room(8192); g.fa = room(2048); both(give_sums, g); for (int i = 0; i < n; i++) { const float a = g.sums[i] + (parts_ > 1 ? g.sums[2048 + i] : 0), b = g.sums[1024 + i] + (parts_ > 1 ? g.sums[3072 + i] : 0), m = a / (float)p->C0, s = 1 / sqrtf(b / (float)p->C0 - m * m + nm->eps); g.fa[i] = (f16)s; g.fa[1024 + i] = (f16)(-m * s); } }
	both(give_part, g); if (p->C > p->C0) both(give_again, g); used = back; t_give += cv_now() - t0;
}
static void give_strip(const struct prod *p, const f16 *x, enum act act, int a, int b) { const double t0 = cv_now(); const struct garg g = { .p = p, .x = x, .C1 = p->C0, .act = act, .t0 = a, .t1 = b }; both(give_part, g); if (p->C > p->C0) both(give_again, g); t_give += cv_now() - t0; }
static void run(const struct prod *p) { for (int i = 0; i < p->parts; i++) { struct cv *c = cvs + first[p - P] + i; cv_go(c); t_npu += cv_wait(c); macs += (long)c->W * c->H * c->C * c->N * c->k * c->k; } }
/* results of product p to y; `more`: added to what is there; `pos`: nothing below zero. Every second place where the product's stride is 2 */
struct targ { const struct prod *p; f16 *y; int N, more, pos, t0, t1; };
static void take_part(const void *v_, int part, int parts)
{
	const struct targ *g = v_; const struct prod *p = g->p; const struct cv *c = cvs + first[p - P]; const int W = p->W, H = p->H, four = p->how == 1, more = g->more, N4 = p->N / 4; const float *unit = (const float *)(F + p->unit), *bias = (const float *)(F + p->bias); const v8 low = vdupq_n_f16(g->pos ? 0 : (f16)-65504);
	for (int n = g->N * part / parts; n < g->N * (part + 1) / parts; n++) {
		for (int ph = 0; ph < (four ? 4 : 1); ph++) for (int q = 0; q < p->parts; q++) { const int n4 = n + ph * N4; f16 *o = four ? wide + (size_t)ph * (size_t)(W * H) : g->y + (size_t)n * (size_t)(W * H); const v8 u = vdupq_n_f16((f16)(unit[n4] * 64)), b = vdupq_n_f16((f16)bias[n4]);	/* x/64: no number of 16 bits is too large, none of the units too small */
		 const struct cv *k = c + q; const uint8_t *s0 = cv_out + k->out + (size_t)(n4 % 4) * (k->tout / 4) + (size_t)(n4 / 4) * (size_t)(k->tw * k->th) * 2; const int keep = q || (more && !four); const v8 l = q + 1 == p->parts ? low : vdupq_n_f16((f16)-65504), b0 = q ? vdupq_n_f16(0) : b;
			for (int ty = g->t0; ty < g->t1; ty++) for (int tx = 0; tx < k->ntx; tx++) { const uint8_t *s = s0 + (size_t)(ty * k->ntx + tx) * k->tout; f16 *d = o + (size_t)(ty * k->th) * (size_t)W + tx * k->tw;
				for (int cy = 0; cy < k->th / 4; cy++, d += 4 * W) for (int cx = 0; cx < k->tw; cx += 4, s += 32) { const uint8x16_t lo = vld1q_u8(s), hi = vld1q_u8(s + 16); v8 e = vcvtq_n_f16_s16(vreinterpretq_s16_u8(vzip1q_u8(lo, hi)), 6), f = vcvtq_n_f16_s16(vreinterpretq_s16_u8(vzip2q_u8(lo, hi)), 6);
					v8 be = b0, bf = b0; if (keep) { be = vaddq_f16(be, vcombine_f16(vld1_f16(d + cx), vld1_f16(d + W + cx))); bf = vaddq_f16(bf, vcombine_f16(vld1_f16(d + 2 * W + cx), vld1_f16(d + 3 * W + cx))); }
					e = vmaxnmq_f16(vfmaq_f16(be, e, u), l); f = vmaxnmq_f16(vfmaq_f16(bf, f, u), l); vst1_f16(d + cx, vget_low_f16(e)); vst1_f16(d + W + cx, vget_high_f16(e)); vst1_f16(d + 2 * W + cx, vget_low_f16(f)); vst1_f16(d + 3 * W + cx, vget_high_f16(f)); } } }
		if (!four) continue;
		f16 *e = g->y + (size_t)n * (size_t)(4 * W * H) + (size_t)(g->t0 * c->th * 4 * W); for (int i = g->t0 * c->th; i < g->t1 * c->th; i++) for (int o_ = 0; o_ < 2; o_++) for (int x = 0; x < W; x += 8, e += 16) { const f16 *l = wide + (size_t)((2 * o_) * H + i) * (size_t)W + x, *r = l + (size_t)H * (size_t)W; const float16x8x2_t z = { { vld1q_f16(l), vld1q_f16(r) } }; vst2q_f16(e, z); }
	}
}
static void take_(const struct prod *p, f16 *y, int N, int more, int pos) { const double t0 = cv_now(); const struct targ g = { p, y, N, more, pos, 0, cvs[first[p - P]].nty }; both(take_part, g); t_take += cv_now() - t0; }
#define take(p, y, N, more) take_(p, y, N, more, 0)
/* product p, whose input is there, and the input of the next one, strip by strip while the processor is still at work: for parts without norms */
static void flow(const struct prod *p, f16 *y, int N, int more, int pos, const struct prod *next, enum act act)
{
	struct cv *c = cvs + first[p - P]; const struct cv *n = next ? cvs + first[next - P] : NULL; const int big = p->how == 1 ? 2 : 1; int got = 0, given = 0; cv_go(c); const double t0 = cv_now(); double busy = 0; macs += (long)c->W * c->H * c->C * c->N * c->k * c->k;
	while (got < c->nty) {
		int r = cv_ready(c) / c->ntx; if (r <= got) { if (cv_now() - t0 > 2.5) { cv_wait(c); r = c->nty; } else { breathe(); continue; } }
		const double t1 = cv_now(); const struct targ g = { p, y, N, more, pos, got, r }; both(take_part, g); got = r; const double t2 = cv_now(); t_take += t2 - t1; busy += t2 - t1;
		if (next) { const int lines = got * c->th * big; int t = lines >= next->H ? n->nty : (lines - 1) / n->th; if (t > given) { give_strip(next, y, act, given, t); given = t; } busy += cv_now() - t2; }
	}
	cv_wait(c); t_npu += cv_now() - t0 - busy;	/* only what was waited for */
}
static f16 *go(const char *name, const f16 *x, const struct norm *nm, enum act act, int N) { const struct prod *p = find(name); give(p, x, NULL, p->C0, nm, act); run(p); f16 *y = room((size_t)N * (size_t)(p->W * p->H)); take(p, y, N, 0); return y; }

/* ---- attention: c[m][n] = a[m][l] * b[l][n], all in 16-bit floats, b in panels of 16 */
static void times(const f16 *a, int la, const f16 *b, int l, int m, int n, f16 *c, int lc)	/* b: [n/16][l][16] */
{
	for (int j = 0; j < n; j += 16, b += l * 16) for (int i = 0; i < m; i += 6) {
		const int r = m - i < 6 ? m - i : 6; v8 s[6][2]; for (int q = 0; q < 6; q++) s[q][0] = s[q][1] = vdupq_n_f16(0); const f16 *z = b, *e = a + (size_t)i * (size_t)la;
		if (r == 6) for (int k = 0; k < l; k++, z += 16) { const v8 x = vld1q_f16(z), y = vld1q_f16(z + 8); for (int q = 0; q < 6; q++) { s[q][0] = vfmaq_n_f16(s[q][0], x, e[q * la + k]); s[q][1] = vfmaq_n_f16(s[q][1], y, e[q * la + k]); } }
		else for (int k = 0; k < l; k++, z += 16) { const v8 x = vld1q_f16(z), y = vld1q_f16(z + 8); for (int q = 0; q < r; q++) { s[q][0] = vfmaq_n_f16(s[q][0], x, e[q * la + k]); s[q][1] = vfmaq_n_f16(s[q][1], y, e[q * la + k]); } }
		for (int q = 0; q < r; q++) { f16 *d = c + (size_t)(i + q) * (size_t)lc + j; vst1q_f16(d, s[q][0]); vst1q_f16(d + 8, s[q][1]); }
	}
}
static void softmax(f16 *a, int n)
{
	v8 m = vld1q_f16(a); for (int i = 8; i < n; i += 8) m = vmaxnmq_f16(m, vld1q_f16(a + i)); const float top = vmaxnmvq_f16(m); v4 sum = vdupq_n_f32(0); static float e[1088];
	for (int i = 0; i < n; i += 8) { const v8 v = vld1q_f16(a + i); for (int h = 0; h < 2; h++) { v4 x = vmulq_n_f32(vsubq_f32(h ? vcvt_high_f32_f16(v) : vcvt_f32_f16(vget_low_f16(v)), vdupq_n_f32(top)), 1.44269504f); x = vmaxnmq_f32(x, vdupq_n_f32(-60)); const v4 k = vrndmq_f32(x), f = vsubq_f32(x, k); v4 p = vfmaq_f32(vdupq_n_f32(.2276f), f, vdupq_n_f32(.0790f)); p = vfmaq_f32(vdupq_n_f32(.6954f - .0021f), p, f); p = vfmaq_f32(vdupq_n_f32(1), p, f); p = vreinterpretq_f32_s32(vaddq_s32(vreinterpretq_s32_f32(p), vshlq_n_s32(vcvtq_s32_f32(k), 23))); vst1q_f32(e + i + 4 * h, p); sum = vaddq_f32(sum, p); } }
	const float s = 1 / vaddvq_f32(sum); for (int i = 0; i < n; i += 8) vst1q_f16(a + i, vcombine_f16(vcvt_f16_f32(vmulq_n_f32(vld1q_f32(e + i), s)), vcvt_f16_f32(vmulq_n_f32(vld1q_f32(e + i + 4), s))));
}
static void turn(const f16 *x, int C, int n, f16 *y, int ly)	/* x[C][n] -> y[n][C] */
{
	for (int c = 0; c < C; c += 8) for (int i = 0; i < n; i += 8) { v8 a[8], b[8]; for (int j = 0; j < 8; j++) a[j] = vld1q_f16(x + (size_t)(c + j) * (size_t)n + i);
		for (int j = 0; j < 4; j++) { b[2 * j] = vzip1q_f16(a[j], a[j + 4]); b[2 * j + 1] = vzip2q_f16(a[j], a[j + 4]); } for (int j = 0; j < 4; j++) { a[2 * j] = vzip1q_f16(b[j], b[j + 4]); a[2 * j + 1] = vzip2q_f16(b[j], b[j + 4]); } for (int j = 0; j < 4; j++) { b[2 * j] = vzip1q_f16(a[j], a[j + 4]); b[2 * j + 1] = vzip2q_f16(a[j], a[j + 4]); }
		for (int j = 0; j < 8; j++) vst1q_f16(y + (size_t)(i + j) * (size_t)ly + c, b[j]); }
}
/* q[C][P], k[C][M], v[C][M] -> [C][P]. M of k and v is a whole number of 16; `words`: how many of them count */
struct aarg { const f16 *q, *k, *v; f16 *out, *scratch; int C, P_, M, words, heads, past; };	/* past: every place sees only itself and those before it */
static size_t ascratch(int P_, int M, int d) { const size_t dd = (size_t)((d + 15) & ~15), p = (size_t)P_, m = (size_t)M; return p * (size_t)d + m * (size_t)d + p * m + m * dd + p * dd + 64; }
static void attend_part(const void *v_, int part, int parts)
{
	const struct aarg *g = v_; const int C = g->C, P_ = g->P_, M = g->M, d = C / g->heads, dd = (d + 15) & ~15; f16 *qt = g->scratch + (size_t)part * ascratch(P_, M, d), *kb = qt + (size_t)P_ * (size_t)d, *a = kb + (size_t)M * (size_t)d, *vb = a + (size_t)P_ * (size_t)M, *y = vb + (size_t)M * (size_t)dd; const f16 s = (f16)(1 / sqrtf((float)d));
	for (int h = g->heads * part / parts; h < g->heads * (part + 1) / parts; h++) {
		const f16 *qh = g->q + (size_t)(h * d) * (size_t)P_, *kh = g->k + (size_t)(h * d) * (size_t)M, *vh = g->v + (size_t)(h * d) * (size_t)M; turn(qh, d, P_, qt, d); for (size_t i = 0; i < (size_t)P_ * (size_t)d; i += 8) vst1q_f16(qt + i, vmulq_n_f16(vld1q_f16(qt + i), s));
		for (int j = 0; j < M; j += 16) for (int i = 0; i < d; i++) memcpy(kb + (size_t)(j * d + i * 16), kh + (size_t)i * (size_t)M + j, 32);
		times(qt, d, kb, d, P_, M, a, M); for (int i = 0; i < P_; i++) { f16 *r = a + (size_t)i * (size_t)M; for (int j = g->past ? i + 1 : g->words; j < M; j++) r[j] = -60000; softmax(r, M); }
		if (d % 16) memset(vb, 0, (size_t)M * (size_t)dd * 2); for (int j = 0; j < d; j += 8) for (int i = 0; i < M; i += 8) { f16 t[64]; for (int r = 0; r < 8; r++) vst1q_f16(t + 8 * r, vld1q_f16(vh + (size_t)(j + r) * (size_t)M + i)); f16 *o = vb + (size_t)(j / 16) * (size_t)M * 16 + i * 16 + j % 16; for (int r = 0; r < 8; r++) for (int w = 0; w < 8; w++) o[r * 16 + w] = t[w * 8 + r]; }
		times(a, M, vb, M, P_, dd, y, dd); f16 *o = g->out + (size_t)(h * d) * (size_t)P_; if (d % 16 == 0) turn(y, P_, d, o, P_); else for (int j = 0; j < d; j++) for (int i = 0; i < P_; i++) o[j * P_ + i] = y[i * dd + j];
	}
}
/* the same on the processor for the large maps: 32 x 32 places, 8 heads of 80. Keys, then values, are the weights: made here, a byte each. The shares of 1024 places need more than
 * 8 bits: they go in as high and low part, two maps below each other. The low part swings around 0, or the sums of 1024 of them would overflow */
enum { AP = 1024, AD = 80, AH = 8 }; static struct cv ask_[AH], tell_[AH]; static int on_chip;
struct carg { const f16 *q, *k, *v; f16 *out; float *ku, *vu, *norm; };
static inline uint8x16_t code16(int8x16_t v) { const int8x16_t z = veorq_s8(vshlq_n_s8(v, 1), vshrq_n_s8(v, 7)); return vshrq_n_u8(vrbitq_u8(vreinterpretq_u8_s8(z)), 1); }
static inline float peak(const f16 *x, int n) { v8 m = vdupq_n_f16(0); for (int i = 0; i < n; i += 8) m = vmaxnmq_f16(m, vabsq_f16(vld1q_f16(x + i))); return vmaxnmvq_f16(m) + 1e-4f; }
static inline int8x16_t whole(const f16 *x, v8 s) { return vcombine_s8(vqmovn_s16(vcvtnq_s16_f16(vmulq_f16(vld1q_f16(x), s))), vqmovn_s16(vcvtnq_s16_f16(vmulq_f16(vld1q_f16(x + 8), s)))); }
/* weights [n of N][c of C] from planes x[c][n] (by = 1) or x[n][c] (by = 0), each result with a scale of its own */
static void chip_ask(const void *v_, int part, int parts)	/* queries as input, keys as weights */
{
	const struct carg *g = v_;
	for (int h = AH * part / parts; h < AH * (part + 1) / parts; h++) {
		const struct cv *c = ask_ + h; const f16 *q = g->q + h * AD * AP, *k = g->k + h * AD * AP; static f16 f[AD * AP], top[AP]; v8 m; float qs[AD]; (void)m;
		for (int i = 0; i < AP; i += 8) vst1q_f16(top + i, vdupq_n_f16((f16)1e-3f));
		for (int j = 0; j < AD; j++) {		/* the inputs' scales go into the weights */
			qs[j] = peak(q + j * AP, AP) / 127; const v8 s = vdupq_n_f16((f16)(1 / qs[j])), w = vdupq_n_f16((f16)(qs[j] * 32)); int8_t *in = cv_in + c->in + (size_t)(j % 4) * (c->tin / 4) + (size_t)(j / 4) * (size_t)(c->cw * c->ch) * 16;
			for (int t = 0; t < c->nty; t++) { const int off = t * c->th * 32; int8_t *o = in + (size_t)t * c->tin; for (int y = 0; y < c->th; y += 4) for (int x = 0; x < 32; x += 16, o += 64) { uint32x4x4_t z; for (int r = 0; r < 4; r++) z.val[r] = vreinterpretq_u32_s8(whole(q + j * AP + off + (y + r) * 32 + x, s)); vst4q_u32((uint32_t *)(void *)o, z); } }
			for (int i = 0; i < AP; i += 8) { const v8 a = vmulq_f16(vld1q_f16(k + j * AP + i), w); vst1q_f16(f + j * AP + i, a); vst1q_f16(top + i, vmaxnmq_f16(vld1q_f16(top + i), vabsq_f16(a))); }
		}
		static f16 is[AP]; for (int i = 0; i < AP; i += 8) vst1q_f16(is + i, inv(vmulq_n_f16(vld1q_f16(top + i), (f16)(1 / 63.0f)))); for (int i = 0; i < AP; i++) g->ku[h * AP + i] = 1 / (float)is[i] / 32 * (float)(1 << c->sh) / sqrtf(AD);
		static uint8_t s_[AP][AD] __attribute__((aligned(64))); for (int j = 0; j < AD; j += 16) for (int i = 0; i < AP; i += 16) { uint8x16_t a[16], b[16]; for (int r = 0; r < 16; r++) { const f16 *x = f + (j + r) * AP + i; a[r] = code16(vcombine_s8(vqmovn_s16(vcvtnq_s16_f16(vmulq_f16(vld1q_f16(x), vld1q_f16(is + i)))), vqmovn_s16(vcvtnq_s16_f16(vmulq_f16(vld1q_f16(x + 8), vld1q_f16(is + i + 8)))))); }
			for (int w = 0; w < 4; w++) { for (int r = 0; r < 8; r++) b[2 * r] = vzip1q_u8(a[r], a[r + 8]), b[2 * r + 1] = vzip2q_u8(a[r], a[r + 8]); memcpy(a, b, sizeof a); } for (int r = 0; r < 16; r++) vst1q_u8(s_[i + r] + j, a[r]); }
		for (int i = 0; i < AP; i++) { uint8x16x4_t z; z = vld4q_u8(s_[i]); for (int b = 0; b < 4; b++) { uint8_t *o = cv_stream(c, i, b); uint8_t t[32] = { 0 }; vst1q_u8(t, z.val[b]); for (int r = 0; r < 4; r++) t[16 + r] = s_[i][64 + 4 * r + b]; vst1q_u8(o, vld1q_u8(t)); vst1q_u8(o + 16, vld1q_u8(t + 16)); } }
	}
}
static void chip_tell(const void *v_, int part, int parts)	/* shares out of the scores, as input; values as weights */
{
	const struct carg *g = v_;
	for (int h = AH * part / parts; h < AH * (part + 1) / parts; h++) {
		const struct cv *c = ask_ + h, *e = tell_ + h; static f16 top[AP]; static float sum[AP]; for (int i = 0; i < AP; i++) top[i] = (f16)-65000, sum[i] = 0; const float *ku = g->ku + h * AP;
		/* places lie in cells of 4 x 4 on both sides, in the same order: no need to put them into lines. cell i of map: tiles follow each other */
		#define SCORE(m_, t_) (cv_out + c->out + (size_t)(t_) * c->tout + (size_t)((m_) % 4) * (c->tout / 4) + (size_t)((m_) / 4) * (size_t)(32 * c->th) * 2)
		const int per = 32 * c->th; for (int m = 0; m < AP; m++) { const v8 u = vdupq_n_f16((f16)(ku[m] * 64)); for (int t = 0; t < c->nty; t++) { const uint8_t *s = SCORE(m, t); f16 *o = top + t * per; for (int i = 0; i < per; i += 16, s += 32) { const uint8x16_t lo = vld1q_u8(s), hi = vld1q_u8(s + 16); vst1q_f16(o + i, vmaxnmq_f16(vld1q_f16(o + i), vmulq_f16(vcvtq_n_f16_s16(vreinterpretq_s16_u8(vzip1q_u8(lo, hi)), 6), u))); vst1q_f16(o + i + 8, vmaxnmq_f16(vld1q_f16(o + i + 8), vmulq_f16(vcvtq_n_f16_s16(vreinterpretq_s16_u8(vzip2q_u8(lo, hi)), 6), u))); } } }
		static f16 share[AP * AP]; for (int m = 0; m < AP; m++) { const v8 u = vdupq_n_f16((f16)(ku[m] * 64)); for (int t = 0; t < c->nty; t++) { const uint8_t *s = SCORE(m, t); const int o = t * per; for (int i = 0; i < per; i += 16, s += 32) { const uint8x16_t lo = vld1q_u8(s), hi = vld1q_u8(s + 16); for (int r = 0; r < 2; r++) { const int p = o + i + 8 * r; const v8 x = vsubq_f16(vmulq_f16(vcvtq_n_f16_s16(vreinterpretq_s16_u8(r ? vzip2q_u8(lo, hi) : vzip1q_u8(lo, hi)), 6), u), vld1q_f16(top + p)); const v8 a = vreinterpretq_f16_u16(vandq_u16(vreinterpretq_u16_f16(rexp(x)), vcgtq_f16(x, vdupq_n_f16((f16)-9.6f)))); vst1q_f16(share + m * AP + p, a); vst1q_f32(sum + p, vaddq_f32(vld1q_f32(sum + p), vcvt_f32_f16(vget_low_f16(a)))); vst1q_f32(sum + p + 4, vaddq_f32(vld1q_f32(sum + p + 4), vcvt_high_f32_f16(a))); } } } }
		static f16 gain[AP]; for (int i = 0; i < AP; i++) { float z = 1200 / sum[i]; if (z > 126) z = 126; gain[i] = (f16)z; g->norm[h * AP + i] = 1 / (z * sum[i]); }
		const int n2 = 32 * e->th; for (int m = 0; m < AP; m++) { int8_t *o0 = cv_in + e->in + (size_t)(m % 4) * (e->tin / 4) + (size_t)(m / 4) * (size_t)(e->cw * e->ch) * 16; for (int p = 0; p < AP; p += 16) { const int16x8_t a = vcvtnq_s16_f16(vmulq_n_f16(vmulq_f16(vld1q_f16(share + m * AP + p), vld1q_f16(gain + p)), 128)), b = vcvtnq_s16_f16(vmulq_n_f16(vmulq_f16(vld1q_f16(share + m * AP + p + 8), vld1q_f16(gain + p + 8)), 128));
			vst1q_s8(o0 + (size_t)(p / n2) * e->tin + p % n2, vcombine_s8(vmovn_s16(vrshrq_n_s16(a, 7)), vmovn_s16(vrshrq_n_s16(b, 7)))); vst1q_s8(o0 + (size_t)((AP + p) / n2) * e->tin + (AP + p) % n2, vcombine_s8(vmovn_s16(vsubq_s16(a, vshlq_n_s16(vrshrq_n_s16(a, 7), 7))), vmovn_s16(vsubq_s16(b, vshlq_n_s16(vrshrq_n_s16(b, 7), 7))))); } }
		for (int j = 0; j < AD; j++) { const f16 *x = g->v + (h * AD + j) * AP; const float u = peak(x, AP) / 63; g->vu[h * AD + j] = u * (float)(1 << e->sh); const v8 s = vdupq_n_f16((f16)(1 / u)); uint8_t *o[4]; for (int b = 0; b < 4; b++) o[b] = cv_stream(e, j, b); for (int i = 0; i < AP; i += 64) { uint8_t t[64]; for (int r = 0; r < 4; r++) vst1q_u8(t + 16 * r, code16(whole(x + i + 16 * r, s))); const uint8x16x4_t z = vld4q_u8(t); for (int b = 0; b < 4; b++) vst1q_u8(o[b] + i / 4, z.val[b]); } }
	}
}
static void chip_end(const void *v_, int part, int parts)
{
	const struct carg *g = v_;
	for (int j = AH * AD * part / parts; j < AH * AD * (part + 1) / parts; j++) { const int h = j / AD, n = j % AD; const struct cv *e = tell_ + h; const float *norm = g->norm + h * AP; const int n2 = 32 * e->th; static f16 t[AP]; const v4 u = vdupq_n_f32(g->vu[j]);
		const uint8_t *s0 = cv_out + e->out + (size_t)(n % 4) * (e->tout / 4) + (size_t)(n / 4) * (size_t)n2 * 2;
		for (int p = 0; p < AP; p += 16) { const uint8_t *a = s0 + (size_t)(p / n2) * e->tout + (size_t)(p % n2) * 2, *b = s0 + (size_t)((AP + p) / n2) * e->tout + (size_t)((AP + p) % n2) * 2; const uint8x16x2_t ha = { { vld1q_u8(a), vld1q_u8(a + 16) } }, lb = { { vld1q_u8(b), vld1q_u8(b + 16) } };
			for (int r = 0; r < 2; r++) { const int16x8_t x = vreinterpretq_s16_u8(r ? vzip2q_u8(ha.val[0], ha.val[1]) : vzip1q_u8(ha.val[0], ha.val[1])), y = vreinterpretq_s16_u8(r ? vzip2q_u8(lb.val[0], lb.val[1]) : vzip1q_u8(lb.val[0], lb.val[1])); const int q = p + 8 * r; const v4 l = vmulq_f32(vcvtq_f32_s32(vaddw_s16(vshll_n_s16(vget_low_s16(x), 7), vget_low_s16(y))), vmulq_f32(u, vld1q_f32(norm + q))), m = vmulq_f32(vcvtq_f32_s32(vaddw_s16(vshll_n_s16(vget_high_s16(x), 7), vget_high_s16(y))), vmulq_f32(u, vld1q_f32(norm + q + 4))); vst1q_f16(t + q, vcombine_f16(vcvt_f16_f32(vmulq_n_f32(l, 1 / 128.0f)), vcvt_f16_f32(vmulq_n_f32(m, 1 / 128.0f)))); } }
		f16 *o = g->out + j * AP; for (int y = 0; y < 32; y += 4) for (int x = 0; x < 32; x += 4) for (int r = 0; r < 4; r++) vst1_f16(o + (y + r) * 32 + x, vld1_f16(t + (y * 8 + x) * 4 + 4 * r)); }
}
static f16 *attend_chip(const f16 *q, const f16 *k, const f16 *v)
{
	f16 *out = room(AH * AD * AP); const size_t back = used; struct carg g = { q, k, v, out, (float *)(void *)room(2 * AH * AP), (float *)(void *)room(2 * AH * AD), (float *)(void *)room(2 * AH * AP) };
	double t0 = cv_now(); both(chip_ask, g); t_att += cv_now() - t0; cv_flush(cv_in + ask_[0].in, (size_t)AH * ask_[0].tin * (size_t)ask_[0].nty); for (int h = 0; h < AH; h++) { cv_go(ask_ + h); t_npu += cv_wait(ask_ + h); } t0 = cv_now(); both(chip_tell, g); cv_flush(cv_in + tell_[0].in, (size_t)AH * tell_[0].tin * (size_t)tell_[0].nty); t_att += cv_now() - t0; for (int h = 0; h < AH; h++) { cv_go(tell_ + h); t_npu += cv_wait(tell_ + h); } t0 = cv_now(); both(chip_end, g); t_att += cv_now() - t0; used = back; return out;
}
static f16 *attend_(const f16 *q, const f16 *k, const f16 *v, int C, int P_, int M, int words, int heads, int past)
{
	if (on_chip && P_ == AP && M == AP && C == AH * AD) return attend_chip(q, k, v);
	const double t0 = cv_now(); f16 *out = room((size_t)C * (size_t)P_); const size_t back = used; const struct aarg g = { q, k, v, out, room(2 * ascratch(P_, M, C / heads)), C, P_, M, words, heads, past }; both(attend_part, g); used = back; t_att += cv_now() - t0; return out;
}
#define attend(q, k, v, C, P_, M, words, heads) attend_(q, k, v, C, P_, M, words, heads, 0)
static void tap(const char *n, const f16 *x, size_t k) { const char *d = getenv("DUMP"); if (!d) return; char p[256]; snprintf(p, sizeof p, "%s/%s", d, n); FILE *g = fopen(p, "wb"); fwrite(x, 2, k, g); fclose(g); }
struct marg { f16 *y; const f16 *x; size_t n; };
static void more_part(const void *v, int part, int parts) { const struct marg *g = v; for (size_t i = g->n / 8 * (size_t)part / (size_t)parts * 8; i < g->n / 8 * (size_t)(part + 1) / (size_t)parts * 8; i += 8) vst1q_f16(g->y + i, vaddq_f16(vld1q_f16(g->y + i), vld1q_f16(g->x + i))); }
static void more(f16 *y, const f16 *x, size_t n) { const struct marg g = { y, x, n }; both(more_part, g); }
static void gate_part(const void *v, int part, int parts) { const struct marg *g = v; for (size_t i = g->n / 8 * (size_t)part / (size_t)parts * 8; i < g->n / 8 * (size_t)(part + 1) / (size_t)parts * 8; i += 8) vst1q_f16(g->y + i, vmulq_f16(vld1q_f16(g->y + i), gelu(vld1q_f16(g->x + i)))); }
static void quick_part(const void *v, int part, int parts) { const struct marg *g = v; for (size_t i = g->n / 8 * (size_t)part / (size_t)parts * 8; i < g->n / 8 * (size_t)(part + 1) / (size_t)parts * 8; i += 8) vst1q_f16(g->y + i, quick(vld1q_f16(g->y + i))); }

/* ---- the parts of the network */
static struct norm norm_(const char *n, float eps, int g) { return (struct norm){ tab(cat(n, ".weight")), tab(cat(n, ".bias")), eps, g }; }
/* ---- the text: maps of [channel][80 places]. In 8 bits it falls apart: a few inputs and weights are far larger than the rest. So the inputs go in as high and low half, two maps below
 * each other (the weights are read once), and what was cut off the few large weights is added here. The first place sees only itself: always the same, from a table */
enum { TP = 80, TC = 768, TL = 77, SPLIT = 64 }; static const uint16x8_t not_first = { 0, 65535, 65535, 65535, 65535, 65535, 65535, 65535 }, not_last = { 65535, 65535, 65535, 65535, 65535, 0, 0, 0 };
struct xarg { const struct prod *p; const f16 *x; f16 *v; int C; const float *w, *b; f16 *fa; float *sums; };	/* x: what goes in; v: the same after the norm */
static void text_sums(const void *v_, int part, int parts)
{
	const struct xarg *g = v_; float *s = g->sums + part * 2 * TP; memset(s, 0, 8 * TP); for (int c = g->C * part / parts; c < g->C * (part + 1) / parts; c++) for (int i = 0; i < TP; i += 4) { const v4 x = vcvt_f32_f16(vld1_f16(g->x + c * TP + i)); vst1q_f32(s + i, vaddq_f32(vld1q_f32(s + i), x)); vst1q_f32(s + TP + i, vfmaq_f32(vld1q_f32(s + TP + i), x, x)); }
}
static void text_give_part(const void *v_, int part, int parts)
{
	const struct xarg *g = v_; const struct cv *k = g->p ? cvs + first[g->p - P] : NULL; const float *scale = g->p ? (const float *)(F + g->p->scale) : NULL; const size_t low = !k ? 0 : k->th == 8 ? TP : k->tin;
	for (int c = g->C * part / parts; c < g->C * (part + 1) / parts; c++) {
		const f16 *x = g->x + c * TP; f16 *v = g->v + c * TP; int16x8_t h[10], l[10];
		for (int i = 0; i < 10; i++) { v8 a = vld1q_f16(x + 8 * i); if (g->w) { a = vfmaq_n_f16(vdupq_n_f16((f16)g->b[c]), vfmaq_f16(vld1q_f16(g->fa + TP + 8 * i), a, vld1q_f16(g->fa + 8 * i)), (f16)g->w[c]); if (i == 0) a = vreinterpretq_f16_u16(vandq_u16(vreinterpretq_u16_f16(a), not_first)); if (i == 9) a = vreinterpretq_f16_u16(vandq_u16(vreinterpretq_u16_f16(a), not_last)); vst1q_f16(v + 8 * i, a); } if (!k) continue;
			const v8 z = vmulq_n_f16(a, (f16)scale[c]); h[i] = vmaxq_s16(vminq_s16(vcvtnq_s16_f16(vmulq_n_f16(z, (f16)(1. / SPLIT))), vdupq_n_s16(127)), vdupq_n_s16(-127)); l[i] = vcvtnq_s16_f16(vfmsq_n_f16(z, vcvtq_f16_s16(h[i]), SPLIT)); }
		if (!k) continue;
		int8_t *o = cv_in + k->in + (size_t)(c % 4) * (k->tin / 4) + (size_t)(c / 4) * (size_t)(k->cw * k->ch) * 16; for (int i = 0; i < 10; i += 2) { vst1q_s8(o + 8 * i, vcombine_s8(vqmovn_s16(h[i]), vqmovn_s16(h[i + 1]))); vst1q_s8(o + low + 8 * i, vcombine_s8(vqmovn_s16(l[i]), vqmovn_s16(l[i + 1]))); }
	}
}
static f16 *fa_shared; static float *text_sum;	/* both processes see them */
static void text_give(const struct prod *p, const f16 *x, f16 *v, int C, const struct norm *m)	/* p NULL: only the norm */
{
	const double t0 = cv_now(); struct xarg g = { p, x, v, C, m ? m->w : NULL, m ? m->b : NULL, fa_shared, text_sum };
	if (m) { both(text_sums, g); for (int i = 0; i < TP; i++) { const float a = text_sum[i] + (parts_ > 1 ? text_sum[2 * TP + i] : 0), b = text_sum[TP + i] + (parts_ > 1 ? text_sum[3 * TP + i] : 0), e = a / (float)C, s = 1 / sqrtf(b / (float)C - e * e + m->eps); fa_shared[i] = (f16)s; fa_shared[TP + i] = (f16)(-e * s); } }
	both(text_give_part, g); if (p) { const struct cv *k = cvs + first[p - P]; cv_flush(cv_in + k->in, k->tin * (size_t)k->nty); } t_give += cv_now() - t0;
}
struct yarg { const struct prod *p; const f16 *v; f16 *y; int act; const uint32_t *at; };
static void text_take_part(const void *v_, int part, int parts)
{
	const struct yarg *g = v_; const struct prod *p = g->p; const struct cv *k = cvs + first[p - P]; const float *unit = (const float *)(F + p->unit), *bias = (const float *)(F + p->bias); const size_t low = k->th == 8 ? 2 * TP : k->tout; const struct { uint16_t c; f16 v; } *e = (const void *)(g->at + p->N + 1);
	for (int n = p->N * part / parts; n < p->N * (part + 1) / parts; n++) {
		const uint8_t *s = cv_out + k->out + (size_t)(n % 4) * (k->tout / 4) + (size_t)(n / 4) * (size_t)(k->tw * k->th) * 2; v8 a[10]; const v8 b = vdupq_n_f16((f16)bias[n]); const f16 hu = (f16)(unit[n] * 64 * SPLIT), lu = (f16)(unit[n] * 64);
		for (int i = 0; i < 5; i++) { const uint8x16_t hl = vld1q_u8(s + 32 * i), hh = vld1q_u8(s + 32 * i + 16), ll = vld1q_u8(s + low + 32 * i), lh = vld1q_u8(s + low + 32 * i + 16); a[2 * i] = vfmaq_n_f16(vfmaq_n_f16(b, vcvtq_n_f16_s16(vreinterpretq_s16_u8(vzip1q_u8(hl, hh)), 6), hu), vcvtq_n_f16_s16(vreinterpretq_s16_u8(vzip1q_u8(ll, lh)), 6), lu); a[2 * i + 1] = vfmaq_n_f16(vfmaq_n_f16(b, vcvtq_n_f16_s16(vreinterpretq_s16_u8(vzip2q_u8(hl, hh)), 6), hu), vcvtq_n_f16_s16(vreinterpretq_s16_u8(vzip2q_u8(ll, lh)), 6), lu); }
		for (uint32_t j = g->at[n]; j < g->at[n + 1]; j++) { const f16 *x = g->v + (size_t)e[j].c * TP; const f16 w = e[j].v; for (int i = 0; i < 10; i++) a[i] = vfmaq_n_f16(a[i], vld1q_f16(x + 8 * i), w); }
		f16 *y = g->y + (size_t)n * TP; for (int i = 0; i < 10; i++) vst1q_f16(y + 8 * i, g->act ? quick(a[i]) : a[i]);
	}
}
static void text_take(const struct prod *p, const f16 *v, f16 *y, int act) { const double t0 = cv_now(); char n[128]; snprintf(n, sizeof n, "%s.fix", p->name); const struct yarg g = { p, v, y, act, (const uint32_t *)(const void *)tab(n) }; both(text_take_part, g); t_take += cv_now() - t0; }
static void text_wait(const struct prod *p) { struct cv *c = cvs + first[p - P]; t_npu += cv_wait(c); macs += (long)c->W * c->H * c->C * c->N; }
static void text_go(const struct prod *p) { cv_go(cvs + first[p - P]); }
static f16 *words(const int *ids)		/* [768][80] */
{
	const f16 *te = (const f16 *)(const void *)tab("text_model.embeddings.token_embedding.weight"); const float *pe = tab("text_model.embeddings.position_embedding.weight"), *table = tab("text.first"); const size_t M = (size_t)TC * TP; f16 *x = room(M); const size_t back = used; f16 *h = room(M), *q = room(M), *k = room(M), *v = room(M), *f = room(4 * M); char n[128];
	memset(x, 0, M * 2); for (int i = 0; i < TL; i++) for (int c = 0; c < TC; c++) x[c * TP + i] = (f16)((float)te[ids[i] * TC + c] + pe[i * TC + c]);
	for (int l = 0; l < 12; l++) {
		snprintf(n, sizeof n, "text_model.encoder.layers.%d.", l); const struct prod *pq = find(cat(n, "self_attn.q_proj")), *pk = find(cat(n, "self_attn.k_proj")), *pv = find(cat(n, "self_attn.v_proj")), *po = find(cat(n, "self_attn.out_proj")), *p1 = find(cat(n, "mlp.fc1")), *p2 = find(cat(n, "mlp.fc2"));
		struct norm m = norm_(cat(n, "layer_norm1"), 1e-5f, 0); text_give(pq, x, h, TC, &m); text_go(pq); text_wait(pq); text_go(pk); text_take(pq, h, q, 0); text_wait(pk); text_go(pv); text_take(pk, h, k, 0); text_wait(pv); text_take(pv, h, v, 0);	/* the same input three times */
		for (int c = 0; c < TC; c++) { k[c * TP] = (f16)table[(2 * l) * TC + c]; v[c * TP] = (f16)table[(2 * l + 1) * TC + c]; }
		const size_t mark = used; f16 *o = attend_(q, k, v, TC, TP, TP, TL, 12, 1); for (int c = 0; c < TC; c++) { o[c * TP] = 0; for (int i = TL; i < TP; i++) o[c * TP + i] = 0; } text_give(po, o, o, TC, NULL); text_go(po); text_wait(po); text_take(po, o, q, 0); more(x, q, M); used = mark;
		m = norm_(cat(n, "layer_norm2"), 1e-5f, 0); text_give(p1, x, h, TC, &m); text_go(p1); text_wait(p1); text_take(p1, h, f, 1); for (int c = 0; c < 4 * TC; c++) { f[c * TP] = 0; for (int i = TL; i < TP; i++) f[c * TP + i] = 0; } text_give(p2, f, f, 4 * TC, NULL); text_go(p2); text_wait(p2); text_take(p2, f, q, 0); more(x, q, M);
	}
	const struct norm m = norm_("text_model.final_layer_norm", 1e-5f, 0); text_give(NULL, x, x, TC, &m); for (int c = 0; c < TC; c++) x[c * TP] = (f16)table[24 * TC + c]; used = back; return x;
}
static void first_conv(const float *z, f16 *y)		/* 4 -> 320: too thin for the processor, and every error here goes straight into the picture */
{
	const float *w = tab("conv_in.weight"), *b = tab("conv_in.bias"); static float p[4][66 * 72]; for (int c = 0; c < 4; c++) for (int i = 0; i < 64; i++) memcpy(p[c] + (i + 1) * 72 + 1, z + (c * 64 + i) * 64, 256);
	for (int n = 0; n < 320; n++) for (int i = 0; i < 64; i++) for (int x = 0; x < 64; x += 8) { v4 s = vdupq_n_f32(b[n]), t = s; for (int j = 0; j < 36; j++) { const float *q = p[j / 9] + (i + j % 9 / 3) * 72 + x + j % 3; s = vfmaq_n_f32(s, vld1q_f32(q), w[n * 36 + j]); t = vfmaq_n_f32(t, vld1q_f32(q + 4), w[n * 36 + j]); } vst1q_f16(y + (n * 64 + i) * 64 + x, vcombine_f16(vcvt_f16_f32(s), vcvt_f16_f32(t))); }
}
static void last_conv(const f16 *x, float *e)		/* norm, function, 320 -> 4 */
{
	const float *w = tab("conv_out.weight"), *b = tab("conv_out.bias"); const struct norm m = norm_("conv_norm_out", 1e-5f, 32); static f16 p[66 * 72]; static float a[4][4096]; for (int n = 0; n < 4; n++) for (int i = 0; i < 4096; i++) a[n][i] = b[n];
	for (int g = 0; g < 32; g++) {
		double s1 = 0, s2 = 0; for (int i = 0; i < 10 * 4096; i++) { const float v = x[(size_t)g * 40960 + (size_t)i]; s1 += v; s2 += v * v; } const float mean = (float)(s1 / 40960), q = (float)(1 / sqrt(s2 / 40960 - (s1 / 40960) * (s1 / 40960) + m.eps));
		for (int c = g * 10; c < g * 10 + 10; c++) { const v8 mu = vdupq_n_f16((f16)(q * m.w[c])), ad = vdupq_n_f16((f16)(m.b[c] - mean * q * m.w[c])); for (int i = 0; i < 64; i++) for (int j = 0; j < 64; j += 8) vst1q_f16(p + (i + 1) * 72 + 1 + j, silu(vfmaq_f16(ad, vld1q_f16(x + (c * 64 + i) * 64 + j), mu)));
			for (int n = 0; n < 4; n++) { const float *k = w + (n * 320 + c) * 9; for (int i = 0; i < 64; i++) for (int j = 0; j < 64; j += 4) { float *o = a[n] + i * 64 + j; v4 s = vld1q_f32(o); for (int r = 0; r < 9; r++) s = vfmaq_n_f32(s, vcvt_f32_f16(vld1_f16(p + (i + r / 3) * 72 + j + r % 3)), k[r]); vst1q_f32(o, s); } } }
	}
	memcpy(e, a, sizeof a);
}
static f16 *resnet(const char *n, const f16 *x, const f16 *x2, int C1)	/* x2: a map from the way down, behind x */
{
	const struct prod *a = find(cat(n, ".conv1")), *b = find(cat(n, ".conv2")); struct norm m = norm_(cat(n, ".norm1"), 1e-5f, 32); const size_t size = (size_t)b->N * (size_t)(b->W * b->H); give(a, x, x2, C1, &m, SILU); run(a); f16 *h = room(size); take(a, h, a->N, 0);
	m = norm_(cat(n, ".norm2"), 1e-5f, 32); give(b, h, NULL, b->C0, &m, SILU); run(b); if (a->C0 != a->N) { const struct prod *s = find(cat(n, ".conv_shortcut")); take(b, h, b->N, 0); give(s, x, x2, C1, NULL, PLAIN); run(s); take(s, h, s->N, 1); } else { memcpy(h, x, size * 2); take(b, h, b->N, 1); }
	tap(n, h, size); return h;
}
/* a product whose inputs have single values far out of the range of 8 bits: the processor gets them cut off; what is missing is added here, from the weights of their channels, while the
 * processor is at work. A few thousand values of a million, but without them a bicycle loses a wheel */
enum { FAR = 8192 }; struct far_ { uint16_t c, at; float d; }; struct farg { const struct prod *p; const f16 *x; const int8_t *col; const float *cs; f16 *sum, *y; struct far_ *e; int *n; uint16_t *slot, *place; int slots; };
static void far_find(const void *v_, int part, int parts)
{
	const struct farg *g = v_; const struct prod *p = g->p; const float *scale = (const float *)(F + p->scale); const int n = p->W * p->H; struct far_ *e = g->e + part * FAR; int k = 0;
	for (int c = p->C0 * part / parts; c < p->C0 * (part + 1) / parts; c++) { const f16 *x = g->x + (size_t)c * (size_t)n; const float top = 127 / scale[c]; if (peak(x, n) <= top * (127.5f / 127)) continue; for (int i = 0; i < n && k < FAR; i++) { const float v = x[i]; if (fabsf(v) > top * (127.5f / 127)) e[k++] = (struct far_){ (uint16_t)c, (uint16_t)i, v - copysignf(top, v) }; } }
	g->n[part] = k;
}
static void far_sum(const void *v_, int part, int parts)	/* half of the results each */
{
	const struct farg *g = v_; const int N = g->p->N, a = N / 16 * part / parts * 16, b = N / 16 * (part + 1) / parts * 16; for (int s = 0; s < g->slots; s++) memset(g->sum + (size_t)s * (size_t)N + a, 0, (size_t)(b - a) * 2);
	for (int q = 0; q < parts; q++) for (const struct far_ *e = g->e + q * FAR, *z = e + g->n[q]; e < z; e++) { const int8_t *w = g->col + (size_t)e->c * (size_t)N; f16 *s = g->sum + (size_t)g->slot[e->at] * (size_t)N; const f16 k = (f16)(e->d * g->cs[e->c] * 128); for (int i = a; i < b; i += 16) { const int8x16_t u = vld1q_s8(w + i); vst1q_f16(s + i, vfmaq_n_f16(vld1q_f16(s + i), vcvtq_n_f16_s16(vmovl_s8(vget_low_s8(u)), 7), k)); vst1q_f16(s + i + 8, vfmaq_n_f16(vld1q_f16(s + i + 8), vcvtq_n_f16_s16(vmovl_high_s8(u), 7), k)); } }
}
static void far_add(const void *v_, int part, int parts) { const struct farg *g = v_; const int N = g->p->N, n = g->p->W * g->p->H; for (int i = N * part / parts; i < N * (part + 1) / parts; i++) { f16 *y = g->y + (size_t)i * (size_t)n; for (int s = 0; s < g->slots; s++) y[g->place[s]] += g->sum[(size_t)s * (size_t)N + (size_t)i]; } }
static f16 *beyond(const struct prod *p, const f16 *x)
{
	const int n = p->W * p->H; f16 *y = room((size_t)p->N * (size_t)n); const size_t back = used; give(p, x, NULL, p->C0, NULL, PLAIN);
	struct farg g = { .p = p, .x = x, .col = (const int8_t *)tab(cat(p->name, ".col")), .cs = tab(cat(p->name, ".colscale")), .y = y, .e = (void *)room(2 * FAR * sizeof(struct far_) / 2), .n = (void *)room(16), .slot = (void *)room(n), .place = (void *)room(n) };
	for (int q = 0; q < p->parts; q++) { struct cv *c = cvs + first[p - P] + q; cv_go(c); macs += (long)c->W * c->H * c->C * c->N;
		if (!q) { const double t0 = cv_now(); g.n[0] = g.n[1] = 0; both(far_find, g); memset(g.slot, 255, (size_t)n * 2); for (int h = 0; h < 2; h++) for (int i = 0; i < g.n[h]; i++) { uint16_t *s = g.slot + g.e[h * FAR + i].at; if (*s == 65535) { *s = (uint16_t)g.slots; g.place[g.slots++] = g.e[h * FAR + i].at; } } if (g.slots) { g.sum = room((size_t)g.slots * (size_t)p->N); both(far_sum, g); } far_n += g.n[0] + g.n[1]; t_far += cv_now() - t0; }
		t_npu += cv_wait(c); }
	take(p, y, p->N, 0); if (g.slots) { const double t0 = cv_now(); both(far_add, g); t_far += cv_now() - t0; } used = back; return y;
}
static f16 *transform(const char *n, f16 *x, const f16 *ctx)
{
	const struct prod *in = find(cat(n, ".proj_in")), *back_ = find(cat(n, ".proj_out")); const int C = in->C0, n_ = in->W * in->H; const size_t size = (size_t)C * (size_t)n_; struct norm m = norm_(cat(n, ".norm"), 1e-6f, 32); f16 *h = go(cat(n, ".proj_in"), x, &m, PLAIN, C); char b[128]; const size_t mark = used;
	snprintf(b, sizeof b, "%s.transformer_blocks.0.", n); m = norm_(cat(b, "norm1"), 1e-5f, 0); f16 *q = go(cat(b, "attn1.to_q"), h, &m, PLAIN, C), *k = go(cat(b, "attn1.to_k"), h, &m, PLAIN, C), *v = go(cat(b, "attn1.to_v"), h, &m, PLAIN, C);
	more(h, go(cat(b, "attn1.to_out.0"), attend(q, k, v, C, n_, n_, n_, 8), NULL, PLAIN, C), size); used = mark;
	m = norm_(cat(b, "norm2"), 1e-5f, 0); q = go(cat(b, "attn2.to_q"), h, &m, PLAIN, C); k = go(cat(b, "attn2.to_k"), ctx, NULL, PLAIN, C); v = go(cat(b, "attn2.to_v"), ctx, NULL, PLAIN, C); more(h, go(cat(b, "attn2.to_out.0"), attend(q, k, v, C, n_, 80, 77, 8), NULL, PLAIN, C), size); used = mark;
	m = norm_(cat(b, "norm3"), 1e-5f, 0); f16 *f = go(cat(b, "ff.net.0.proj"), h, &m, PLAIN, 8 * C); const double t0 = cv_now(); const struct marg ga = { f, f + 4 * size, 4 * size }; both(gate_part, ga); t_norm += cv_now() - t0;
	more(h, beyond(find(cat(b, "ff.net.2")), f), size); give(back_, h, NULL, C, NULL, PLAIN); run(back_); take(back_, x, C, 1); tap(n, x, size); return x;
}
static void unet(const float *z, const f16 *ctx, float *eps)
{
	char n[64]; f16 *s[6]; int ns = 0; f16 *x = room(320 * 4096); first_conv(z, x); s[ns++] = x; const int ch[3] = { 320, 640, 1280 };
	for (int i = 0; i < 3; i++) { snprintf(n, sizeof n, "down_blocks.%d.resnets.0", i); x = resnet(n, x, NULL, i ? ch[i - 1] : 320); snprintf(n, sizeof n, "down_blocks.%d.attentions.0", i); if (i) x = transform(n, x, ctx); s[ns++] = x; snprintf(n, sizeof n, "down_blocks.%d.downsamplers.0.conv", i); if (i < 2) { x = go(n, x, NULL, PLAIN, ch[i]); s[ns++] = x; } }
	int C = 1280; for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 2; j++) { ns--; snprintf(n, sizeof n, "up_blocks.%d.resnets.%d", i, j); x = resnet(n, x, s[ns], C); C = ch[2 - i]; snprintf(n, sizeof n, "up_blocks.%d.attentions.%d", i, j); if (i < 2) x = transform(n, x, ctx); } 
		if (i < 2) { snprintf(n, sizeof n, "up_blocks.%d.upsamplers.0.conv", i); const struct prod *p = find(n); give(p, x, NULL, C, NULL, PLAIN); run(p); x = room((size_t)C * (size_t)(4 * p->W * p->H)); take(p, x, C, 0); }
	}
	last_conv(x, eps);
}
static uint8_t *shared_rgb;
static void rgb_part(const void *v, int part, int parts)
{
	const struct marg *g = v; const f16 *o = g->y; enum { N_ = 512 * 512 }; const v8 m = vdupq_n_f16(255); for (int i = N_ * part / parts; i < N_ * (part + 1) / parts; i += 8) { uint8x8x3_t t; for (int c = 0; c < 3; c++) t.val[c] = vqmovn_u16(vcvtnq_u16_f16(vmulq_f16(vld1q_f16(o + c * N_ + i), m))); vst3_u8(shared_rgb + 3 * i, t); }
}
static const struct prod *layer(int l, int c) { char n[64]; if (c < 0) snprintf(n, sizeof n, "decoder.layers.%d", l); else snprintf(n, sizeof n, "decoder.layers.%d.conv.%d", l, c); return find(n); }
static void decode(const float *z, uint8_t *rgb)
{
	static const int blocks[] = { 2, 3, 4, -6, 7, 8, 9, -11, 12, 13, 14, -16, 17, 0 }; f16 *x = room(4 * 4096); for (int i = 0; i < 4 * 4096; i++) x[i] = (f16)(tanhf(z[i] / 3) * 3);
	#define LAYER(l, c_) layer(l, c_)
	const struct prod *p = LAYER(0, -1); give(p, x, NULL, 4, NULL, PLAIN); int S = 64; x = room(64 * 4096); const struct prod *q = LAYER(2, 0); flow(p, x, 64, 0, 1, q, PLAIN);
	for (int i = 0; blocks[i]; i++) {
		const int l = blocks[i], l2 = blocks[i + 1]; const struct prod *after = !l2 ? LAYER(18, -1) : l2 < 0 ? LAYER(-l2, -1) : LAYER(l2, 0); p = q; q = after;
		if (l < 0) { S *= 2; f16 *y = room(64 * (size_t)S * (size_t)S); flow(p, y, 64, 0, 0, q, PLAIN); x = y; continue; }
		const struct prod *b = LAYER(l, 2), *c = LAYER(l, 4); const size_t mark = used; f16 *h = room(64 * (size_t)S * (size_t)S); flow(p, h, 64, 0, 0, b, RELU); flow(b, h, 64, 0, 0, c, RELU); flow(c, x, 64, 1, 1, q, PLAIN); used = mark;
	}
	f16 *o = room(3 * 512 * 512); flow(q, o, 3, 0, 0, NULL, PLAIN); const struct marg g = { o, (const f16 *)(const void *)rgb, 0 }; both(rgb_part, g); memcpy(rgb, shared_rgb, 3 * 512 * 512);
}
static uint64_t dice = 88172645463325252ull;
static double even(void) { dice ^= dice << 13; dice ^= dice >> 7; dice ^= dice << 17; return ((double)(dice >> 11) + .5) / 9007199254740992.0; }
static void throw_dice(uint64_t seed, float *z) { dice = seed * 6364136223846793005ull + 1442695040888963407ull; for (int i = 0; i < 8; i++) even(); for (int i = 0; i < 4 * 4096; i += 2) { const double r = sqrt(-2 * log(even())), a = 6.283185307179586 * even(); z[i] = (float)(r * cos(a)); z[i + 1] = (float)(r * sin(a)); } }
static double draw(const int *ids, const float *noise, uint8_t *rgb)	/* seconds */
{
	static float x[4 * 4096], e[4 * 4096], z[4 * 4096]; t_npu = t_give = t_take = t_att = t_norm = t_far = 0; far_n = 0; macs = 0; used = 0; const double t1 = cv_now(), sigma = 14.614641; f16 *ctx = words(ids); tap("ctx", ctx, 768 * 80); const double t2 = cv_now();
	for (int i = 0; i < 4 * 4096; i++) x[i] = (float)(noise[i] * sigma / sqrt(sigma * sigma + 1)); unet(x, ctx, e); { const char *d = getenv("DUMP"); char p[256]; if (d) { snprintf(p, sizeof p, "%s/eps32", d); FILE *q = fopen(p, "wb"); fwrite(e, 4, 4 * 4096, q); fclose(q); } }
	for (int i = 0; i < 4 * 4096; i++) z[i] = (float)(sigma * ((double)noise[i] - (double)e[i])); const double t3 = cv_now(), g3 = t_give, k3 = t_take, n3 = t_npu; used = 0; decode(z, rgb); const double t4 = cv_now();
	fprintf(stderr, "text %.0f ms, network %.0f ms, decoder %.0f ms: %.0f ms. Processor %.0f, input %.0f, results %.0f, attention %.0f, gates %.0f, %d far values %.1f; %.1f G products, room %zu MB; of it in the decoder: processor %.0f, input %.0f, results %.0f\n", (t2 - t1) * 1e3, (t3 - t2) * 1e3, (t4 - t3) * 1e3, (t4 - t1) * 1e3, t_npu * 1e3, t_give * 1e3, t_take * 1e3, t_att * 1e3, t_norm * 1e3, far_n, t_far * 1e3, (double)macs / 1e9, high >> 20, (t_npu - n3) * 1e3, (t_give - g3) * 1e3, (t_take - k3) * 1e3); return t4 - t1;
}
int main(int argc, char **argv)		/* draw MODEL SENTENCE OUT.png [SEED [HOW OFTEN]]; the chip's weights are made once, beside MODEL */
{
	if (argc < 4) { fprintf(stderr, "draw MODEL SENTENCE OUT.png [SEED or a file of noise [HOW OFTEN]]\n"); return 2; }
	const double t0 = cv_now(); const int f = open(argv[1], O_RDONLY); struct stat st; if (f < 0 || fstat(f, &st)) { perror(argv[1]); return 1; } F = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, f, 0); if (F == MAP_FAILED || memcmp(F, "SDXSPK01", 8)) { fprintf(stderr, "no weights\n"); return 1; }
	np_ = (int)((const uint32_t *)F)[2]; nt_ = (int)((const uint32_t *)F)[3]; P = (const void *)(F + ((const uint64_t *)F)[2]); Tb = (const void *)(P + np_); arena = mmap(NULL, ARENA, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0); text_sum = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0); fa_shared = (f16 *)(void *)(text_sum + 4 * TP); shared_rgb = mmap(NULL, 3 * 512 * 512, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
	char own[300]; snprintf(own, sizeof own, "%.*sruntime.ncp", (int)(strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 - argv[0] : 0), argv[0]); if (cv_start(own, 416ul << 20, 44ul << 20, 36ul << 20)) return 1;
	for (int i = 0; i < np_; i++) { first[i] = ncv; static int turn_; uint32_t in = !strncmp(P[i].name, "decoder", 7) && turn_++ % 2 ? 22u << 20 : 0, out = !strncmp(P[i].name, "text", 4) ? (uint32_t)(i % 6) << 20 : 0; for (int q = 0; q < P[i].parts; q++) { struct cv *c = cvs + ncv++; const int Cq = P[i].C / P[i].parts; *c = (struct cv){ .pin = P[i].pin ? (const uint16_t *)(F + P[i].pin) + q * Cq : NULL, .pout = { P[i].pout[0], P[i].pout[1], P[i].pout[2], P[i].pout[3] }, .nz = P[i].nz, .W = P[i].W, .H = P[i].H, .C = Cq, .N = P[i].N, .k = P[i].k, .sh = P[i].sh, .rk = P[i].rk, .S1 = P[i].S1, .in = in, .out = out };
		if (cv_plan(c)) { fprintf(stderr, "%s does not fit\n", P[i].name); return 1; } in += c->tin * (uint32_t)(c->ntx * c->nty); out += c->tout * (uint32_t)(c->ntx * c->nty); if (in > 44u << 20 || out > 36u << 20) { fprintf(stderr, "%s: buffers\n", P[i].name); return 1; } } }
	char kept[400]; snprintf(kept, sizeof kept, "%s.chip", argv[1]); int made = 0;
	if (cv_load(kept, cvs, ncv)) { made = 1; char w8[400]; snprintf(w8, sizeof w8, "%s.w8", argv[1]); const int g8 = open(w8, O_RDONLY); struct stat s8; const int8_t *raw = g8 < 0 || fstat(g8, &s8) ? MAP_FAILED : mmap(NULL, (size_t)s8.st_size, PROT_READ, MAP_PRIVATE, g8, 0); if (raw == MAP_FAILED) { perror(w8); return 1; }
		 for (int i = 0; i < np_; i++) for (int q = 0; q < P[i].parts; q++) { struct cv *c = cvs + first[i] + q; if (cv_weights(c, raw + P[i].w + (size_t)(q * c->C * c->k * c->k), P[i].C) < 0) { fprintf(stderr, "%s: weights\n", P[i].name); return 1; } } if (cv_save(kept)) perror(kept); }
	on_chip = !getenv("NOCHIP"); uint32_t ai = 0, ao = 0, ti = 0, to = 0; for (int h = 0; on_chip && h < AH; h++) {
		ask_[h] = (struct cv){ .W = 32, .H = 32, .C = AD, .N = AP, .k = 1, .sh = 5, .rk = 7, .S1 = 32, .in = ai, .out = ao }; tell_[h] = (struct cv){ .W = 32, .H = 64, .C = AP, .N = AD, .k = 1, .sh = 2, .rk = 7, .S1 = 256, .in = ti, .out = to };
		if (cv_plan(ask_ + h) || cv_plan(tell_ + h) || ask_[h].tw != 32 || tell_[h].tw != 32 || cv_live(ask_ + h) || cv_live(tell_ + h)) { fprintf(stderr, "attention does not fit\n"); return 1; } ai += ask_[h].tin * (uint32_t)ask_[h].nty; ao += ask_[h].tout * (uint32_t)ask_[h].nty; ti += tell_[h].tin * (uint32_t)tell_[h].nty; to += tell_[h].tout * (uint32_t)tell_[h].nty; cvs[ncv++] = ask_[h]; cvs[ncv++] = tell_[h];
	}
	cv_done(cvs, ncv); for (int h = 0; on_chip && h < AH; h++) ask_[h] = cvs[ncv - 2 * AH + 2 * h], tell_[h] = cvs[ncv - 2 * AH + 2 * h + 1]; if (!getenv("ALONE")) second(); double plan = 0; for (int i = 0; i < ncv; i++) plan += cvs[i].best; size_t ml = 0; for (int i = 0; i < nt_; i++) if (!strcmp(Tb[i].name, "merges")) ml = Tb[i].n; struct clip *words_ = clip_open((const char *)(const void *)tab("merges"), ml);
	fprintf(stderr, "ready after %.2f s%s; %d products in %d pieces, planned: %.0f ms\n", cv_now() - t0, made ? " (the chip's weights were made)" : "", np_, ncv, plan * 1e3);
	static char from_[1024]; if (!strcmp(argv[2], "-")) { const ssize_t n = read(0, from_, sizeof from_ - 1); from_[n > 0 ? n : 0] = 0; argv[2] = from_; }	/* not in the command line, which everybody can read */
	static int ids[77]; static float noise[4 * 4096]; static uint8_t rgb[3 * 512 * 512]; const int pieces = clip_read(words_, argv[2], ids); if (pieces < 3) { fprintf(stderr, "no sentence\n"); return 2; }
	FILE *g = argc > 4 ? fopen(argv[4], "rb") : NULL; if (g) { if (fread(noise, 4, 4 * 4096, g) != 4 * 4096) return 1; fclose(g); } else throw_dice(argc > 4 ? strtoull(argv[4], NULL, 10) : 1, noise);
	double best = 99; for (int again = argc > 5 ? atoi(argv[5]) : 1; again > 0; again--) { const double t = draw(ids, noise, rgb); if (t < best) best = t; }
	if (!strcmp(argv[3], "-http")) { uint8_t *o = malloc(png_size(512, 512) + 200); const size_t n = png(rgb, 512, 512, o); char h[200]; const int k = snprintf(h, sizeof h, "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", n); int ok = write(1, h, (size_t)k) == k; for (size_t at = 0; ok && at < n;) { const ssize_t w = write(1, o + at, n - at); ok = w > 0; if (ok) at += (size_t)w; } cv_stop(); return !ok; }
	uint8_t *out = malloc(png_size(512, 512)); const size_t n = png(rgb, 512, 512, out); g = fopen(argv[3], "wb"); if (!g || fwrite(out, 1, n, g) != n || fclose(g)) { perror(argv[3]); return 1; } fprintf(stderr, "%s: %.3f s\n", argv[3], best); cv_stop(); return 0;
}
