/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ops.c: the operations of ops.h in portable C (NEON for the one big product, so that tests on a Mac end soon) */
#include "ops.h"
#include <stdlib.h>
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
		for (int r = 0; r < 8; r++)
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

/* four rows, eight outputs at a time: eight sums in flight, so the core never waits for one of them */
static void rows4_q4(const int8_t *x, const int32_t *gs, int G, const uint8_t *p, int32_t *out, int stride)
{
	const int8_t *sc = (const int8_t *)p + 128;
	const uint8_t *w = p + 128 + G * 32;
	const uint8x16_t m15 = vdupq_n_u8(15);

	for (int c = 0; c < 32; c += 8) {
		int32x4_t S[8], m0 = vld1q_s32((const int32_t *)p + c), m1 = vld1q_s32((const int32_t *)p + c + 4);
		for (int i = 0; i < 8; i++) S[i] = vdupq_n_s32(0);
		for (int g = 0; g < G; g++) {
			const uint8_t *v = w + g * 512 + 4 * c;
			const int8_t *a = x + g * 256;
			int16x8_t s = vreinterpretq_s16_s8(vld1q_s8(sc + 128 * (g / 4) + 64 * (g % 4 / 2) + 2 * c));
			s = g & 1 ? vshrq_n_s16(s, 8) : vshrq_n_s16(vshlq_n_s16(s, 8), 8);
			const int32x4_t s0 = vmovl_s16(vget_low_s16(s)), s1 = vmovl_high_s16(s);
			int32x4_t a0 = vdupq_n_s32(-8 * gs[g]), b0 = a0, a1 = vdupq_n_s32(-8 * gs[G + g]), b1 = a1, a2 = vdupq_n_s32(-8 * gs[2 * G + g]), b2 = a2, a3 = vdupq_n_s32(-8 * gs[3 * G + g]), b3 = a3;
			for (int k = 0; k < 4; k++) {
				const uint8x16_t u0 = vld1q_u8(v + 128 * k), u1 = vld1q_u8(v + 128 * k + 16);
				const int8x16_t l0 = vreinterpretq_s8_u8(vandq_u8(u0, m15)), h0 = vreinterpretq_s8_u8(vshrq_n_u8(u0, 4)), l1 = vreinterpretq_s8_u8(vandq_u8(u1, m15)), h1 = vreinterpretq_s8_u8(vshrq_n_u8(u1, 4));
				const int8x16_t y = vld1q_s8(a + 64 * k), z = vld1q_s8(a + 64 * k + 32);
				a0 = vdotq_laneq_s32(a0, l0, y, 0); b0 = vdotq_laneq_s32(b0, l1, y, 0); a1 = vdotq_laneq_s32(a1, l0, y, 1); b1 = vdotq_laneq_s32(b1, l1, y, 1);
				a2 = vdotq_laneq_s32(a2, l0, y, 2); b2 = vdotq_laneq_s32(b2, l1, y, 2); a3 = vdotq_laneq_s32(a3, l0, y, 3); b3 = vdotq_laneq_s32(b3, l1, y, 3);
				a0 = vdotq_laneq_s32(a0, h0, z, 0); b0 = vdotq_laneq_s32(b0, h1, z, 0); a1 = vdotq_laneq_s32(a1, h0, z, 1); b1 = vdotq_laneq_s32(b1, h1, z, 1);
				a2 = vdotq_laneq_s32(a2, h0, z, 2); b2 = vdotq_laneq_s32(b2, h1, z, 2); a3 = vdotq_laneq_s32(a3, h0, z, 3); b3 = vdotq_laneq_s32(b3, h1, z, 3);
			}
			S[0] = vmlaq_s32(S[0], a0, s0); S[1] = vmlaq_s32(S[1], b0, s1); S[2] = vmlaq_s32(S[2], a1, s0); S[3] = vmlaq_s32(S[3], b1, s1);
			S[4] = vmlaq_s32(S[4], a2, s0); S[5] = vmlaq_s32(S[5], b2, s1); S[6] = vmlaq_s32(S[6], a3, s0); S[7] = vmlaq_s32(S[7], b3, s1);
		}
		#define FIN(S, m) vcombine_s32(vshrn_n_s64(vmull_s32(vget_low_s32(S), vget_low_s32(m)), 16), vshrn_n_s64(vmull_high_s32(S, m), 16))
		for (int r = 0; r < 4; r++) { vst1q_s32(out + (size_t)r * stride + c, FIN(S[2 * r], m0)); vst1q_s32(out + (size_t)r * stride + c + 4, FIN(S[2 * r + 1], m1)); }
	}
}
static int old1 = -1;	/* OLD1=1: the former code, for comparison */
/* one row, all 32 outputs side by side: eight sums that do not wait for each other, and the weights in the order of the memory */
static void row1_q4(const int8_t *x, const int32_t *gs, int lane, int G, const uint8_t *p, int32_t *out)
{
	const int8_t *sc = (const int8_t *)p + 128;
	const uint8_t *w = p + 128 + G * 32;
	const uint8x16_t m15 = vdupq_n_u8(15);
	int32x4_t S0 = vdupq_n_s32(0), S1 = S0, S2 = S0, S3 = S0, S4 = S0, S5 = S0, S6 = S0, S7 = S0;

	for (int g = 0; g < G; g++, w += 512) {
		const int8_t *a = x + g * 256;
		int32x4_t t0 = vdupq_n_s32(-8 * gs[g]), t1 = t0, t2 = t0, t3 = t0, t4 = t0, t5 = t0, t6 = t0, t7 = t0;
		__builtin_prefetch(w + 2048); __builtin_prefetch(w + 2048 + 128); __builtin_prefetch(w + 2048 + 256); __builtin_prefetch(w + 2048 + 384);
		for (int k = 0; k < 4; k++) {
			const int8x16_t yz = vreinterpretq_s8_s32(vld1q_lane_s32((const int32_t *)(a + 64 * k + 32) + lane, vld1q_dup_s32((const int32_t *)(a + 64 * k) + lane), 1));
			#define COL(i, t) { const uint8x16_t u = vld1q_u8(w + 128 * k + 16 * i); t = vdotq_laneq_s32(vdotq_laneq_s32(t, vreinterpretq_s8_u8(vandq_u8(u, m15)), yz, 0), vreinterpretq_s8_u8(vshrq_n_u8(u, 4)), yz, 1); }
			COL(0, t0) COL(1, t1) COL(2, t2) COL(3, t3) COL(4, t4) COL(5, t5) COL(6, t6) COL(7, t7)
		}
		const int8_t *q = sc + 128 * (g / 4) + 64 * (g % 4 / 2);
		int8x16x4_t b = vld1q_s8_x4(q);
		if (g & 1) for (int i = 0; i < 4; i++) b.val[i] = vreinterpretq_s8_s16(vshrq_n_s16(vreinterpretq_s16_s8(b.val[i]), 8));
		else for (int i = 0; i < 4; i++) b.val[i] = vreinterpretq_s8_s16(vshrq_n_s16(vshlq_n_s16(vreinterpretq_s16_s8(b.val[i]), 8), 8));
		#define H(i) vreinterpretq_s16_s8(b.val[i])
		S0 = vmlaq_s32(S0, t0, vmovl_s16(vget_low_s16(H(0)))); S1 = vmlaq_s32(S1, t1, vmovl_high_s16(H(0)));
		S2 = vmlaq_s32(S2, t2, vmovl_s16(vget_low_s16(H(1)))); S3 = vmlaq_s32(S3, t3, vmovl_high_s16(H(1)));
		S4 = vmlaq_s32(S4, t4, vmovl_s16(vget_low_s16(H(2)))); S5 = vmlaq_s32(S5, t5, vmovl_high_s16(H(2)));
		S6 = vmlaq_s32(S6, t6, vmovl_s16(vget_low_s16(H(3)))); S7 = vmlaq_s32(S7, t7, vmovl_high_s16(H(3)));
		#undef H
	}
	const int32x4_t S[8] = { S0, S1, S2, S3, S4, S5, S6, S7 };
	for (int i = 0; i < 8; i++) {
		const int32x4_t m = vld1q_s32((const int32_t *)p + 4 * i);
		vst1q_s32(out + 4 * i, vcombine_s32(vshrn_n_s64(vmull_s32(vget_low_s32(S[i]), vget_low_s32(m)), 16), vshrn_n_s64(vmull_high_s32(S[i], m), 16)));
	}
}

void panel_q4(const int8_t *a, const int32_t *gsum, int rows, int K, const uint8_t *p, int32_t *out, int stride)
{
	const int G = K / 32;
	for (int r = 0; r < rows;) {
		const int8_t *x = a + (size_t)(r / 8) * 8 * K;
		if (rows - r >= 4) {
			rows4_q4(x + r % 8 * 4, gsum + (size_t)r * G, G, p, out + (size_t)r * stride, stride);
			r += 4;
		} else {
			if (old1 < 0) old1 = getenv("OLD1") != 0;
			if (old1) rows_q4(x, gsum + (size_t)r * G, 1, r % 8, G, p, out + (size_t)r * stride, stride);
			else row1_q4(x, gsum + (size_t)r * G, r % 8, G, p, out + (size_t)r * stride);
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
		const int8_t *x = a + (size_t)(r / 8) * 8 * K + r % 8 * 4;
		int32_t S[32] = { 0 };
		for (int g = 0; g < G; g++) {
			int32_t t[32] = { 0 };
			for (int v = 0; v < 4; v++)
				for (int c = 0; c < 32; c++)
					for (int i = 0; i < 4; i++) {
						uint8_t b = w[(g * 4 + v) * 128 + c * 4 + i];
						t[c] += (b & 15) * x[(g * 4 + v) * 64 + i] + (b >> 4) * x[(g * 4 + v) * 64 + 32 + i];
					}
			for (int c = 0; c < 32; c++)
				S[c] += sc[128 * (g / 4) + 64 * (g % 4 / 2) + 2 * c + g % 2] * (t[c] - 8 * gsum[(size_t)r * G + g]);
		}
		for (int c = 0; c < 32; c++)
			out[(size_t)r * stride + c] = (int64_t)S[c] * M[c] >> 16;
	}
}
#endif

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
