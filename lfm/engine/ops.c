/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ops.c: the operations of ops.h in portable C (NEON for the one big product, so that tests on a Mac end soon) */
#include "ops.h"
#ifdef __ARM_FEATURE_DOTPROD
#include <arm_neon.h>
#endif

static inline int16_t sat16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

void group_sums(const int8_t *a, int K, int32_t *g)
{
	for (int i = 0; i < K; i += 32) {
		int32_t s = 0;
		for (int j = 0; j < 32; j++)
			s += a[i + j];
		*g++ = s;
	}
}

void row_q4(const int8_t *a, const uint8_t *w, int G, int32_t *out)
{
	for (int g = 0; g < G; g++, a += 32, w += 16) {
#ifdef __ARM_FEATURE_DOTPROD
		int32x4x2_t x = vld2q_s32((const int32_t *)a);
		uint8x16_t u = vld1q_u8(w);
		out[g] = vaddvq_s32(vdotq_s32(vdotq_s32(vdupq_n_s32(0), vreinterpretq_s8_u8(vandq_u8(u, vdupq_n_u8(15))), vreinterpretq_s8_s32(x.val[0])),
			vreinterpretq_s8_u8(vshrq_n_u8(u, 4)), vreinterpretq_s8_s32(x.val[1])));
#else
		int32_t s = 0;
		for (int i = 0; i < 16; i++)
			s += (w[i] & 15) * a[i / 4 * 8 + i % 4] + (w[i] >> 4) * a[i / 4 * 8 + 4 + i % 4];
		out[g] = s;
#endif
	}
}

int maxabs_s16(const int16_t *x, int n)
{
	int m = 0;
	for (int i = 0; i < n; i++) {
		int v = x[i] < 0 ? -x[i] : x[i];
		m = v > m ? v : m;
	}
	return m > 32767 ? 32767 : m;
}

int32_t quant_s16_s8(const int16_t *x, int n, int R, int e, int8_t *a)
{
	int32_t s = 0;
	for (int i = 0; i < n; i++) {
		int32_t v = (((x[i] * R + 16384) >> 15) + (1 << e >> 1)) >> e;
		v = v > 127 ? 127 : v < -127 ? -127 : v;
		a[i] = v;
		s += v;
	}
	return s;
}

void swish_s16(const int16_t *x, int n, int shl, const int16_t *sig, int16_t *y)
{
	for (int i = 0; i < n; i++)
		y[i] = (x[i] * lut(sig, sat16(x[i] * (1 << shl))) + 16384) >> 15;
}

void pack8(const int8_t *a, int lda, int m, int k, int8_t *o)
{
	for (int i = 0; i < m; i += 8, o += 8 * k)
		if (m - i == 1)		/* a row alone stays as it is: 1/8 of the cache */
			for (int j = 0; j < k; j++)
				o[j] = a[(size_t)i * lda + j];
		else for (int r = 0; r < 8; r++)
			for (int j = 0; j < k; j += 4)
				for (int b = 0; b < 4; b++)
					o[8 * j + 4 * r + b] = i + r < m ? a[(size_t)(i + r) * lda + j + b] : 0;
}

#ifdef __ARM_FEATURE_DOTPROD
/* R rows (1 or 4) at once: they share the unpacked weights */
static inline __attribute__((always_inline)) void rows_q4(const int8_t *x, const int32_t *gs, const int R, int lane, int G, const uint8_t *p, int32_t *out, int stride)
{
	const int8_t *sc = (const int8_t *)p + 128;
	const uint8_t *w = p + 128 + G * 32;
	const uint8x16_t m15 = vdupq_n_u8(15);

	for (int c = 0; c < 32; c += 4) {
		int32x4_t S[4], m = vld1q_s32((const int32_t *)p + c);
		for (int r = 0; r < R; r++)
			S[r] = vdupq_n_s32(0);
		for (int g = 0; g < G; g++) {
			const uint8_t *v = w + g * 512 + 4 * c;
			const int8_t *a = x + g * 256;
			int32x4_t t[4], s = vreinterpretq_s32_s16(vmovl_s8(vld1_s8(sc + 128 * (g / 4) + 64 * (g % 4 / 2) + 2 * c)));
			s = g & 1 ? vshrq_n_s32(s, 16) : vshrq_n_s32(vshlq_n_s32(s, 16), 16);
			for (int r = 0; r < R; r++)
				t[r] = vdupq_n_s32(-8 * gs[r * G + g]);
			for (int k = 0; k < 4; k++) {
				uint8x16_t u = vld1q_u8(v + 128 * k);
				int8x16_t l = vreinterpretq_s8_u8(vandq_u8(u, m15)), h = vreinterpretq_s8_u8(vshrq_n_u8(u, 4)), y = vld1q_s8(a + 64 * k), z = vld1q_s8(a + 64 * k + 32);
				if (R == 1) {
					y = vreinterpretq_s8_s32(vdupq_n_s32(((const int32_t *)(a + 64 * k))[lane]));
					z = vreinterpretq_s8_s32(vdupq_n_s32(((const int32_t *)(a + 64 * k + 32))[lane]));
				}
				t[0] = vdotq_laneq_s32(vdotq_laneq_s32(t[0], l, y, 0), h, z, 0);
				if (R == 4) {
					t[1] = vdotq_laneq_s32(vdotq_laneq_s32(t[1], l, y, 1), h, z, 1);
					t[2] = vdotq_laneq_s32(vdotq_laneq_s32(t[2], l, y, 2), h, z, 2);
					t[3] = vdotq_laneq_s32(vdotq_laneq_s32(t[3], l, y, 3), h, z, 3);
				}
			}
			for (int r = 0; r < R; r++)
				S[r] = vmlaq_s32(S[r], t[r], s);
		}
		for (int r = 0; r < R; r++)
			vst1q_s32(out + (size_t)r * stride + c, vcombine_s32(vshrn_n_s64(vmull_s32(vget_low_s32(S[r]), vget_low_s32(m)), 16), vshrn_n_s64(vmull_high_s32(S[r], m), 16)));
	}
}

/* one row, the weights read strictly in order: 32 columns at once, so the core's own prefetcher keeps up */
static void row1_q4(const int8_t *x, const int32_t *gs, int lane, int step, int G, const uint8_t *p, int32_t *out)
{
	const uint8_t *w = p + 128 + G * 32;
	const uint8x16_t m15 = vdupq_n_u8(15);
	int32x4_t S0, S1, S2, S3, S4, S5, S6, S7;
	S0 = S1 = S2 = S3 = S4 = S5 = S6 = S7 = vdupq_n_s32(0);
	for (int g = 0; g < G; g += 2, x += 64 * step) {
		int16x8_t T[8];
		const int8_t *e = (const int8_t *)p + 128 + 128 * (g / 4) + 64 * (g % 4 / 2);
		for (int j = 0; j < 2; j++, w += 512) {
			const int32_t *a = (const int32_t *)(x + 32 * step * j) + lane;
			const int32_t v[8] = { a[0], a[2 * step], a[4 * step], a[6 * step], a[step], a[3 * step], a[5 * step], a[7 * step] };
			const int8x16_t l = vreinterpretq_s8_s32(vld1q_s32(v)), h = vreinterpretq_s8_s32(vld1q_s32(v + 4));
			int32x4_t t0, t1, t2, t3, t4, t5, t6, t7;
			t0 = t1 = t2 = t3 = t4 = t5 = t6 = t7 = vdupq_n_s32(-8 * gs[g + j]);
#define C(t, k, o) { uint8x16_t u = vld1q_u8(w + 128 * k + 16 * o); t = vdotq_laneq_s32(vdotq_laneq_s32(t, vreinterpretq_s8_u8(vandq_u8(u, m15)), l, k), vreinterpretq_s8_u8(vshrq_n_u8(u, 4)), h, k); }
#define A(k) C(t0, k, 0) C(t1, k, 1) C(t2, k, 2) C(t3, k, 3) C(t4, k, 4) C(t5, k, 5) C(t6, k, 6) C(t7, k, 7)
			A(0) A(1) A(2) A(3)
#undef A
#undef C
			__builtin_prefetch(w + 2048); __builtin_prefetch(w + 2048 + 64); __builtin_prefetch(w + 2048 + 128); __builtin_prefetch(w + 2048 + 192);
			__builtin_prefetch(w + 2048 + 256); __builtin_prefetch(w + 2048 + 320); __builtin_prefetch(w + 2048 + 384); __builtin_prefetch(w + 2048 + 448);
			if (!j) { T[0] = vreinterpretq_s16_s32(t0); T[1] = vreinterpretq_s16_s32(t1); T[2] = vreinterpretq_s16_s32(t2); T[3] = vreinterpretq_s16_s32(t3); T[4] = vreinterpretq_s16_s32(t4); T[5] = vreinterpretq_s16_s32(t5); T[6] = vreinterpretq_s16_s32(t6); T[7] = vreinterpretq_s16_s32(t7); }
			else {	/* every group's sum fits 16 bits: two groups side by side, times their two scales, added in pairs */
#define E(S, t, k) { int16x8_t q = vtrn1q_s16(T[k], vreinterpretq_s16_s32(t)), z = vmovl_s8(vld1_s8(e + 8 * k)); int32x4_t r = vmull_s16(vget_low_s16(q), vget_low_s16(z)), y = vmull_high_s16(q, z); S = vaddq_s32(S, vpaddq_s32(r, y)); }
				E(S0, t0, 0) E(S1, t1, 1) E(S2, t2, 2) E(S3, t3, 3) E(S4, t4, 4) E(S5, t5, 5) E(S6, t6, 6) E(S7, t7, 7)
#undef E
			}
		}
	}
#define O(S, c) { int32x4_t m = vld1q_s32((const int32_t *)p + c); vst1q_s32(out + c, vcombine_s32(vshrn_n_s64(vmull_s32(vget_low_s32(S), vget_low_s32(m)), 16), vshrn_n_s64(vmull_high_s32(S, m), 16))); }
	O(S0, 0) O(S1, 4) O(S2, 8) O(S3, 12) O(S4, 16) O(S5, 20) O(S6, 24) O(S7, 28)
#undef O
}

void panel_q4(const int8_t *a, const int32_t *gsum, int rows, int K, const uint8_t *p, int32_t *out, int stride)
{
	const int G = K / 32;
	for (int r = 0; r < rows;) {
		const int8_t *x = a + (size_t)(r / 8) * 8 * K;
		if (rows - r >= 4) {
			rows_q4(x + r % 8 * 4, gsum + (size_t)r * G, 4, 0, G, p, out + (size_t)r * stride, stride);
			r += 4;
		} else {
			row1_q4(x, gsum + (size_t)r * G, r % 8, r % 8 || rows - r > 1 ? 8 : 1, G, p, out + (size_t)r * stride);
			r++;
		}
	}
}
#else
void panel_q4(const int8_t *a, const int32_t *gsum, int rows, int K, const uint8_t *p, int32_t *out, int stride)
{
	const uint32_t *M = (const uint32_t *)p;
	const int8_t *sc = (const int8_t *)p + 128;
	const uint8_t *w = p + 128 + K;		/* K/128 vectors of scales */
	const int G = K / 32;

	for (int r = 0; r < rows; r++) {
		const int step = r % 8 || rows - r > 1 ? 1 : 0;		/* the last row of 8 n + 1 is not interleaved */
		const int8_t *x = a + (size_t)(r / 8) * 8 * K + r % 8 * 4;
		int32_t S[32] = { 0 };
		for (int g = 0; g < G; g++) {
			int32_t t[32] = { 0 };
			for (int v = 0; v < 4; v++)
				for (int c = 0; c < 32; c++)
					for (int i = 0; i < 4; i++) {
						uint8_t b = w[(g * 4 + v) * 128 + c * 4 + i];
						t[c] += step ? (b & 15) * x[(g * 4 + v) * 64 + i] + (b >> 4) * x[(g * 4 + v) * 64 + 32 + i] : (b & 15) * x[(g * 4 + v) * 8 + i] + (b >> 4) * x[(g * 4 + v) * 8 + 4 + i];
					}
			for (int c = 0; c < 32; c++)
				S[c] += sc[128 * (g / 4) + 64 * (g % 4 / 2) + 2 * c + g % 2] * (t[c] - 8 * gsum[(size_t)r * G + g]);
		}
		for (int c = 0; c < 32; c++)
			out[(size_t)r * stride + c] = (int64_t)S[c] * M[c] >> 16;
	}
}
#endif

static void copy_(uint8_t *to, const uint8_t *from, size_t n) { while (n--) *to++ = *from++; }
void panels_q4(const int8_t *a, const int32_t *gsum, int rows, int K, const uint8_t *p, int N, int32_t *out, int stride, int unit, int units)
{
	(void)unit; (void)units;
	if (K == 7680) {	/* the wide matrix lies in the order the DSP reads it: all factors, then sweeps of 1920 inputs: scales, weights */
		uint8_t q[PANEL_BYTES(7680)];
		for (int c = 0; c < N / 32; c++) {
			copy_(q, p + c * 128, 128);
			for (int j = 0; j < 4; j++) {
				const uint8_t *s = p + N * 4 + (size_t)(j * (N / 32) + c) * 17 * 1920;
				copy_(q + 128 + j * 1920, s, 1920);
				copy_(q + 128 + 7680 + j * 1920 * 16, s + 1920, 1920 * 16);
			}
			panel_q4(a, gsum, rows, K, q, out + c * 32, stride);
		}
		return;
	}
	for (int c = 0; c < N; c += 32, p += PANEL_BYTES(K))
		panel_q4(a, gsum, rows, K, p, out + c, stride);
}

uint32_t maxabs_s32(const int32_t *x, int n)
{
	uint32_t m = 0;
	for (int i = 0; i < n; i++) {
		uint32_t a = x[i] < 0 ? -(uint32_t)x[i] : (uint32_t)x[i];
		m = a > m ? a : m;
	}
	return m;
}

void scale_s32_s16(const int32_t *x, int16_t *y, int n, int l, uint32_t m)
{
	for (int i = 0; i < n; i++) {
		int32_t v = l >= 0 ? (int32_t)((uint32_t)x[i] << l) : x[i] >> -l;
		y[i] = sat16(((int32_t)((int64_t)v * m >> 16) + 8192) >> 14);
	}
}

void scale32(const int32_t *x, int16_t *y, int l, uint32_t m) { scale_s32_s16(x, y, 32, l, m); }
int any_above(const int32_t *x, int32_t t)
{
	int n = 0;
	for (int i = 0; i < 32; i++)
		n |= x[i] > t;
	return n;
}

uint32_t sumsq_s16(const int16_t *x, int n)
{
	uint32_t s = 0;
	for (int i = 0; i < n; i++)
		s += (uint32_t)(x[i] * x[i]) >> 10;
	return s;
}

void mulq15_s16(const int16_t *x, const int16_t *y, int16_t *z, int n)
{
	for (int i = 0; i < n; i++)
		z[i] = sat16((x[i] * y[i] + 16384) >> 15);	/* the same as (x*y*2 + 32768) >> 16 without 33 bits */
}

void mulr12_s16(const int16_t *x, const int16_t *y, int16_t *z, int n)
{
	for (int i = 0; i < n; i++)
		z[i] = sat16((x[i] * y[i] + 2048) >> 12);
}

void mulw_s16(const int16_t *x, const int16_t *y, int32_t *z, int n)
{
	for (int i = 0; i < n; i++)
		z[i] = x[i] * y[i];
}

void accum_s32(int32_t *X, const int16_t *y, int n, int m, int s)
{
	for (int i = 0; i < n; i++)
		X[i] += (y[i] * m + (1 << (s - 1))) >> s;
}

void fir_s16(const int16_t *const g[7], const int16_t *w, const uint16_t m[7], int32_t *out, int n)
{
	for (int i = 0; i < n; i++)
		out[i] = 0;
	for (int j = 0; j < 7; j++)
		for (int i = 0; i < n; i++)
			out[i] += (int64_t)(g[j][i] * w[j * n + i]) * m[j] >> 16;
}

void rope_s16(const int16_t *x, const int16_t *cs, int16_t *y)
{
	for (int i = 0; i < 64; i++) {
		int c = cs[i], s = cs[i + 64], a = x[i], b = x[i + 64];
		y[i] = sat16((int32_t)(((int64_t)a * c - (int64_t)b * s + 16384) >> 15));
		y[i + 64] = sat16((int32_t)(((int64_t)b * c + (int64_t)a * s + 16384) >> 15));
	}
}

void rope_row(const int16_t *hi, const int16_t *lo, int16_t *cs)
{
	for (int i = 0; i < 64; i++) {
		int c = hi[i], s = hi[i + 64], d = lo[i], t = lo[i + 64];
		cs[i] = sat16((c * d - s * t + 16384) >> 15);
		cs[i + 64] = sat16((s * d + c * t + 16384) >> 15);
	}
}

void scores_block(const int8_t *q, const int32_t *qsum, int rows, const uint8_t *k, const uint16_t *scale, int32_t *out)
{
	for (int r = 0; r < rows; r++, q += 128) {
		int32_t s[32] = { 0 };
#ifdef __ARM_FEATURE_DOTPROD
		const uint8x16_t f = vdupq_n_u8(128);
		for (int d = 0; d < 128; d += 16) {
			int8x16_t x = vld1q_s8(q + d);
			for (int c = 0; c < 32; c += 4) {
				int32x4_t t = vld1q_s32(s + c);
				const uint8_t *b = k + d * 32 + c * 4;
#define K8(j) vreinterpretq_s8_u8(veorq_u8(vld1q_u8(b + 128 * j), f))
				t = vdotq_laneq_s32(t, K8(0), x, 0); t = vdotq_laneq_s32(t, K8(1), x, 1);
				t = vdotq_laneq_s32(t, K8(2), x, 2); t = vdotq_laneq_s32(t, K8(3), x, 3);
				vst1q_s32(s + c, t);
			}
		}
		(void)qsum;
#else
		for (int d = 0; d < 128; d++)
			for (int t = 0; t < 32; t++)
				s[t] += q[d] * k[d / 4 * 128 + t * 4 + d % 4];
		for (int t = 0; t < 32; t++)
			s[t] -= 128 * qsum[r];
#endif
		for (int t = 0; t < 32; t++)
			out[r * 32 + t] = (int64_t)(s[t] * 512) * scale[t] >> 16;
	}
}

uint32_t softmax_s16(const int32_t *s, int n, int sh, uint32_t m, const int16_t *tab, int16_t *p)
{
	int32_t mx = s[0];
	uint32_t sum = 0;
	for (int i = 1; i < n; i++)
		mx = s[i] > mx ? s[i] : mx;
	for (int i = 0; i < n; i++) {
		uint32_t d = ((uint32_t)mx - (uint32_t)s[i]) >> sh, z;
		d = d > 65535 ? 65535 : d;
		z = d * m >> 15;
		z = z > 65535 ? 65535 : z;
		int k = z >> 8;
		p[i] = tab[k] - ((tab[k] - tab[k + 1]) * (int)(z & 255) >> 8);
		sum += p[i];
	}
	return sum;
}

uint32_t weigh_s16(const int16_t *p, const uint16_t *vs, uint16_t *w, int n, uint32_t *mx)
{
	uint32_t s = 0, m = 0;
	for (int i = 0; i < n; i++) {
		w[i] = (((uint32_t)p[i] * vs[i] >> 14) + 1) >> 1;
		s += w[i];
		m = w[i] > m ? w[i] : m;
	}
	*mx = m;
	return s;
}

uint32_t split_u14(const uint16_t *w, int n, uint32_t m, int sh, int8_t *hi, int8_t *lo)
{
	uint32_t s = 0;
	for (int i = 0; i < n; i++) {
		uint32_t v = ((w[i] * m >> (sh - 1)) + 1) >> 1;
		v = v > 16383 ? 16383 : v;
		hi[i] = v >> 7;
		lo[i] = v & 127;
		s += v;
	}
	return s;
}

void weave(const int8_t *hi, const int8_t *lo, size_t step, int n, int8_t *w)
{
	for (int t = 0; t < n; t++)
		for (int q = 0; q < 4; q++) {
			w[t / 4 * 32 + q * 4 + t % 4] = hi[q * step + t];
			w[t / 4 * 32 + 16 + q * 4 + t % 4] = lo[q * step + t];
		}
}
void values_four(const int8_t *w, int n, const uint8_t *v, int32_t *const out[4])
{
	for (int t = 0; t < n; t += 4, w += 32, v += 128)
		for (int q = 0; q < 4; q++)
			for (int c = 0; c < 32; c++)
				for (int i = 0; i < 4; i++)
					out[q][c] = (int32_t)((uint32_t)out[q][c] + (uint32_t)(v[c * 4 + i] * (w[q * 4 + i] * 128 + w[16 + q * 4 + i])));
}

void values_block(const int8_t *hi, const int8_t *lo, uint32_t wsum, int n, const uint8_t *v, int32_t *out)
{
	int32_t h[32] = { 0 }, l[32] = { 0 };
#ifdef __ARM_FEATURE_DOTPROD
	const uint8x16_t f = vdupq_n_u8(128);
	for (int t = 0; t < n; t += 16) {
		int8x16_t x = vld1q_s8(hi + t), y = vld1q_s8(lo + t);
		for (int c = 0; c < 32; c += 4) {
			const uint8_t *b = v + t * 32 + c * 4;
			int32x4_t a = vld1q_s32(h + c), z = vld1q_s32(l + c);
			int8x16_t k0 = K8(0), k1 = K8(1), k2 = K8(2), k3 = K8(3);
			a = vdotq_laneq_s32(a, k0, x, 0); a = vdotq_laneq_s32(a, k1, x, 1); a = vdotq_laneq_s32(a, k2, x, 2); a = vdotq_laneq_s32(a, k3, x, 3);
			z = vdotq_laneq_s32(z, k0, y, 0); z = vdotq_laneq_s32(z, k1, y, 1); z = vdotq_laneq_s32(z, k2, y, 2); z = vdotq_laneq_s32(z, k3, y, 3);
			vst1q_s32(h + c, a); vst1q_s32(l + c, z);
		}
	}
	for (int d = 0; d < 32; d++)
		out[d] = h[d] * 128 + l[d];
	(void)wsum;
#else
	for (int t = 0; t < n; t++)
		for (int d = 0; d < 32; d++) {
			int b = v[t / 4 * 128 + d * 4 + t % 4];
			h[d] += hi[t] * b;
			l[d] += lo[t] * b;
		}
	for (int d = 0; d < 32; d++)
		out[d] = h[d] * 128 + l[d] - 128 * (int32_t)wsum;
#endif
}

void first_look(const int8_t *a, const uint8_t *w, const uint16_t *f, int blocks, int32_t id[LOOK])
{
	int16_t t[512][16];
	int32_t val[LOOK];
	for (int g = 0; g < 512; g++)
		for (int n = 0; n < 16; n++) {
			int s = 0;
			for (int i = 0; i < 4; i++)
				s += n >> i & 1 ? a[4 * g + i] : -a[4 * g + i];
			t[g][n] = s >> 1;
		}
	for (int i = 0; i < LOOK; i++) { val[i] = INT32_MIN; id[i] = 0; }
	for (int b = 0; b < blocks; b++, w += 32768, f += 128) {
		int16_t s[128] = { 0 };
		for (int k = 0; k < 256; k++)
			for (int c = 0; c < 128; c++) {
				s[c] = sat16(s[c] + t[2 * k][w[k * 128 + c] & 15]);
				s[c] = sat16(s[c] + t[2 * k + 1][w[k * 128 + c] >> 4]);
			}
		for (int c = 0; c < 128; c++) {
			int32_t v = s[c] * (int32_t)f[c] >> 16;
			int k = LOOK - 1;
			if (v <= val[k])
				continue;
			for (; k && val[k - 1] < v; k--) { val[k] = val[k - 1]; id[k] = id[k - 1]; }
			val[k] = v; id[k] = b * 128 + c;
		}
	}
}

void dconv_s16(const int16_t *x0, const int16_t *x1, const int16_t *base, const int16_t *kc, const int f[4], int32_t *y, int n)
{
	for (int i = 0; i < n; i++) {
		y[i] = sat16((base[i] * f[0] + kc[i / 16] * f[1] + 16384) >> 15) * x0[i];
		if (x1)
			y[i] += sat16((base[n + i] * f[2] + kc[128 + i / 16] * f[3] + 16384) >> 15) * x1[i];
	}
}
void shift_s32(int32_t *x, int n, int s)
{
	for (int i = 0; i < n; i++)
		x[i] >>= s;
}
int32_t max_s32(const int32_t *x, int n)
{
	int32_t m = x[0];
	for (int i = 1; i < n; i++)
		m = x[i] > m ? x[i] : m;
	return m;
}
void follow16(const int8_t *p, const int16_t *h, const int8_t *s, const int32_t id[16], int32_t out[16])
{
	for (int c = 0; c < 16; c++) {
		out[c] = 0;
		for (int i = 0; i < 256; i++)
			out[c] += ((p[i] * h[i] + 128) >> 8) * s[(size_t)id[c] * 256 + i];
	}
}

void product8(const int8_t *a, int rows, int K, const uint32_t *M, const int32_t *S, const int8_t *w, int N, int32_t *out, int stride, int again, int unit, int units)
{
	(void)S; (void)again;
	for (int c = 32 * unit; c < N; c += 32 * units)
		for (int g = c; g < c + 32; g += 8)
			for (int r = 0; r < rows; r++) {
				const int8_t *p = w + (size_t)g * K, *x = a + (size_t)r * K;
				int32_t t[8] = { 0 };
#ifdef __ARM_FEATURE_DOTPROD
				int32x4_t t0 = vdupq_n_s32(0), t1 = t0;
				for (int i = 0; i < K; i += 4, p += 32) {
					int8x16_t v = vreinterpretq_s8_s32(vld1q_dup_s32((const int32_t *)(x + i)));
					t0 = vdotq_s32(t0, vld1q_s8(p), v); t1 = vdotq_s32(t1, vld1q_s8(p + 16), v);
				}
				vst1q_s32(t, t0); vst1q_s32(t + 4, t1);
#else
				for (int i = 0; i < K; i += 4, p += 32)
					for (int o = 0; o < 8; o++)
						for (int j = 0; j < 4; j++)
							t[o] += p[o * 4 + j] * x[i + j];
#endif
				for (int o = 0; o < 8; o++)
					out[(size_t)r * stride + g + o] = (int32_t)((int64_t)t[o] * M[g + o] >> 16);
			}
}
void conv9_s16(const int16_t *const x[9], const int16_t *k, int16_t *y, int n)
{
	for (int i = 0; i < n; i++) {
		int s = 0;
		for (int j = 0; j < 9; j++)
			s += (k[j * n + i] * x[j][i] + 16384) >> 15;
		y[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
	}
}
void scores64(const int8_t *q, const int32_t *qsum, int rows, const uint8_t *k, const uint16_t *scale, int32_t *out)
{
	for (int r = 0; r < rows; r++, q += 64)
		for (int t = 0; t < 32; t++) {
			int32_t s = -128 * qsum[r];
			for (int d = 0; d < 64; d++)
				s += q[d] * k[d / 4 * 128 + t * 4 + d % 4];
			out[r * 32 + t] = (int32_t)((int64_t)(int32_t)((uint32_t)s << 9) * scale[t] >> 16);
		}
}
