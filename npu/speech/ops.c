/* SPDX-License-Identifier: GPL-3.0-or-later */
// ops.c: plain C for ops.h, the exact arithmetic every vector version has to repeat
#include "ops.h"
#include <string.h>
#ifdef __ARM_FEATURE_DOTPROD
#include <arm_neon.h>
#endif
static inline s16 sat16(s32 v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
static inline s32 sat32(s64 v) { return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : v; }
static inline s32 rnd15(s64 p) { return sat32((p + 16384) >> 15); }
static inline s32 rshr(s32 v, int s) { return (v + (1 << s >> 1)) >> s; }
static inline s32 mul31(s32 a, s32 b) { return sat32(((s64)a * (b >> 16) + ((s64)a * (b & 65535) >> 16) + 16384) >> 15); }	/* the two-step 32x32 multiply of HVX */
static inline s16 lut(const s16 *t, s16 x) { int i = (x + 32768) >> 8; return t[i] + ((t[256 + i] * (x & 255) + 128) >> 8); }

int maxabs_s16(const s16 *x, int n)
{
	int m = 0;
	for (int i = 0; i < n; i++) { int v = x[i] < 0 ? -x[i] : x[i]; m = v > m ? v : m; }
	return m > 32767 ? 32767 : m;
}

s32 quant_s16_s8(const s16 *x, int n, int R, int e, s8 *a)
{
	s32 s = 0;
	for (int i = 0; i < n; i++) {
		s32 v = rshr((x[i] * R + 16384) >> 15, e);
		v = v > 127 ? 127 : v < -127 ? -127 : v; a[i] = v; s += v;
	}
	return s;
}

s32 rest_s16_s8(const s16 *x, int n, int R, int e, const s8 *a, s8 *b)
{
	s32 s = 0;
	for (int i = 0; i < n; i++) {
		s32 v = ((x[i] * R + 16384) >> 15) - a[i] * (1 << e);
		v = v > 127 ? 127 : v < -127 ? -127 : v; b[i] = v; s += v;
	}
	return s;
}

/* here rows wait one behind the other; the vector version weaves eight at a time */
void pack8(const s8 *a, int lda, int m, int k, s8 *o) { for (int i = 0; i < m; i++) memcpy(o + (size_t)i * k, a + (size_t)i * lda, k); }
static void matmul_s8u8(const s8 *a, int lda, int m, int k, const u8 *w, s32 *acc)
{
	for (int i = 0; i < m; i++, a += lda, acc += 32) {
#ifdef __ARM_FEATURE_DOTPROD
		/* the same sum on the Mac and on the Cortex-A76: signed weights, then 128 x the row sum is put back */
		int32x4_t v[8]; const uint8x16_t f = vdupq_n_u8(128); const u8 *p = w; s32 s = 0; int c, r;
		for (c = 0; c < 8; c++) v[c] = vdupq_n_s32(0);
		for (r = 0; r + 16 <= k; r += 16, p += 512) {
			int8x16_t q = vld1q_s8(a + r); s += vaddlvq_s8(q);
#define L(j) for (c = 0; c < 8; c++) v[c] = vdotq_laneq_s32(v[c], vreinterpretq_s8_u8(veorq_u8(vld1q_u8(p + 128 * j + 16 * c), f)), q, j)
			L(0); L(1); L(2); L(3);
		}
		for (; r < k; r += 4, p += 128) {
			s32 g; memcpy(&g, a + r, 4); int8x16_t q = vreinterpretq_s8_s32(vdupq_n_s32(g)); s += a[r] + a[r + 1] + a[r + 2] + a[r + 3]; L(0);
		}
		for (c = 0; c < 8; c++) vst1q_s32(acc + 4 * c, vaddq_s32(v[c], vdupq_n_s32(128 * s)));
#else
		memset(acc, 0, 128);
		for (int r = 0; r < k; r += 4) for (int c = 0; c < 32; c++) {
			const u8 *p = w + 32 * r + 4 * c;
			acc[c] += a[r] * p[0] + a[r + 1] * p[1] + a[r + 2] * p[2] + a[r + 3] * p[3];
		}
#endif
	}
}

void matmul_p8(const s8 *p, int m, int k, const u8 *w, s32 *acc, const u8 *next) { (void)next; matmul_s8u8(p, k, m, k, w, acc); }

void requant_s32_s16(const s32 *acc, int m, const rowq *q, const s16 *mul, const s32 *bias, s16 *y, int ldy)
{
	for (int i = 0; i < m; i++, acc += 32, y += ldy, q++) for (int c = 0; c < 32; c++) {
		s32 M = (mul[c] * q->r + 16384) >> 15;
		y[c] = sat16(rshr(rnd15((s64)((acc[c] - q->corr) * 16) * M), q->sh) + bias[c]);
	}
}

void requant_add_s32(const s32 *acc, int m, const rowq *q, const s16 *mul, s32 *y, int ldy)
{
	for (int i = 0; i < m; i++, acc += 32, y += ldy, q++) for (int c = 0; c < 32; c++) {
		s32 M = (mul[c] * q->r + 16384) >> 15;
		y[c] += rshr(rnd15((s64)((acc[c] - q->corr) * 256) * M), q->sh);
	}
}

void layernorm_s16(const s16 *x, int n, const s16 *g, const s32 *b, float eps, int sh, s16 *y)
{
	s32 s = 0, hi = 0, lo = 0, mean; int r, t;
	for (int i = 0; i < n; i++) s += x[i];
	mean = (s + n / 2) >> __builtin_ctz(n);				/* n is a power of two, or 3 times one */
	if (n >> __builtin_ctz(n) == 3) mean = (mean * 10923 + 16384) >> 15;
	for (int i = 0; i < n; i++) { s32 d = sat16(x[i] - mean), p = d * d; hi += p >> 15; lo += p & 32767; }	/* exact in two 32-bit sums */
	t = split15(1024 * rsqrt(((float)hi * 32768 + (float)lo) * (1.0f / n) + eps), &r);	/* to unit variance in Q10 */
	for (int i = 0; i < n; i++) y[i] = sat16(rshr(sat16(rshr(sat16(x[i] - mean) * r, t)) * g[i], sh) + b[i]);
}

void swish_s16(const s16 *x, int n, int shl, const s16 *sig, s16 *y)
{
	for (int i = 0; i < n; i++) y[i] = (x[i] * lut(sig, sat16(x[i] * (1 << shl))) + 16384) >> 15;
}

void glu_s16(const s16 *a, const s16 *g, int n, const s16 *sig, s16 *y)
{
	for (int i = 0; i < n; i++) y[i] = (a[i] * lut(sig, g[i]) + 16384) >> 15;
}

void softmax_s32(const s32 *x, int n, const s16 *ex, s8 *p, s8 *q, s32 *sum)
{
	s32 m = x[0], s = 0, t = 0;
	for (int i = 1; i < n; i++) m = x[i] > m ? x[i] : m;
	for (int i = 0; i < n; i++) {
		s32 d = (m - x[i]) >> 1; d = d > 32767 ? 32767 : d;		/* Q11, 16 and more is zero */
		s32 e = ex[d >> 7] + ((ex[256 + (d >> 7)] * (d & 127) + 64) >> 7);
		e = (e * 32512 + 32768) >> 16;					/* 127 is 16256 */
		s += p[i] = (e + 64) >> 7; t += q[i] = e - p[i] * 128;
	}
	sum[0] = s; sum[1] = t;
}

void dwconv_s16(const s16 *const *x, const s16 *w, const s32 *b, int n, int sh, s16 *y)
{
	for (int i = 0; i < n; i++) {
		s32 s = b[i];
		for (int k = 0; k < 9; k++) s += x[k][i] * w[k * n + i];
		y[i] = sat16(s >> sh);
	}
}

void conv0_s16(const s16 *x, const s16 *w, const s32 *b, int n, int sh, s16 *y)
{
	for (int i = 0; i < n; i++) {
		s32 s = b[i];
		for (int k = 0; k < 9; k++) s += x[k] * w[k * n + i];
		s = sat16(s >> sh); y[i] = s > 0 ? s : 0;
	}
}

void add_s16(const s16 *a, const s16 *b, int n, s16 *y) { for (int i = 0; i < n; i++) y[i] = sat16(a[i] + b[i]); }
void relu_s16(s16 *x, int n) { for (int i = 0; i < n; i++) x[i] = x[i] > 0 ? x[i] : 0; }

void pack_k_u8(const s8 *a, int lda, int m, int k, u8 *w)
{
	for (int p = 0; p < m; p += 32, w += 32 * k) for (int c = 0; c < 32; c++) for (int r = 0; r < k; r++)
		w[32 * (r & ~3) + 4 * c + (r & 3)] = p + c < m ? a[(p + c) * lda + r] ^ 128 : 128;
}

void maxabs_cols_s16(const s16 *x, int ldx, int m, int n, s16 *mx)
{
	memset(mx, 0, 2 * n);
	for (int i = 0; i < m; i++, x += ldx) for (int c = 0; c < n; c++) { s16 v = sat16(x[c] < 0 ? -x[c] : x[c]); mx[c] = v > mx[c] ? v : mx[c]; }
}

void pack_v_u8(const s16 *v, int ldv, int m, int n, const s16 *R, int e, u8 *w, int up)
{
	int m4 = (m + up - 1) & ~(up - 1);
	for (int p = 0; p < n; p += 32, w += 32 * m4) for (int r = 0; r < m4; r++) for (int c = 0; c < 32; c++) {
		s32 t = r < m ? rshr((v[r * ldv + p + c] * R[p + c] + 16384) >> 15, e) : 0;
		w[32 * (r & ~3) + 4 * c + (r & 3)] = (t > 127 ? 127 : t < -127 ? -127 : t) + 128;
	}
}

int argmax_s16(const s16 *x, int n)
{
	int b = 0;
	for (int i = 1; i < n; i++) if (x[i] > x[b]) b = i;
	return b;
}

/* the front end: no lane ever looks at its neighbour, so each inner loop is one vector instruction */
#define LANES for (int l = 0; l < 32; l++)
void fft256_s32(s32 (*re)[32], s32 (*im)[32], const s32 *tw)
{
	for (int h = 1; h < 256; h *= 2) for (int j = 0; j < h; j++) {
		s32 c = tw[2 * (j * (256 / h))], s = tw[2 * (j * (256 / h)) + 1];	/* tw[k] = cos, -sin of 2 pi k / 512, Q31 */
		for (int i = j; i < 256; i += 2 * h) LANES {
			s32 a = re[i][l] >> 1, b = im[i][l] >> 1, x = re[i + h][l], y = im[i + h][l];
			s32 u = (mul31(x, c) - mul31(y, s)) >> 1, v = (mul31(x, s) + mul31(y, c)) >> 1;
			re[i][l] = a + u; im[i][l] = b + v; re[i + h][l] = a - u; im[i + h][l] = b - v;
		}
	}
}

void split_s32(s32 (*re)[32], s32 (*im)[32], const s32 *tw, s32 (*pw)[32], s32 *u)
{
	u32 m[32] = { 0 };
	/* X[k] = (Z[k] + conj Z[N-k]) / 2 - i W^k (Z[k] - conj Z[N-k]) / 2, here halved once more; the pair k, N-k together */
	for (int k = 0; k <= 128; k++) {
		int n = (256 - k) & 255; s32 c = tw[2 * k], s = tw[2 * k + 1];
		LANES {
			s32 a = re[k][l] >> 2, b = im[k][l] >> 2, x = re[n][l] >> 2, y = im[n][l] >> 2;
			s32 er = a + x, ei = b - y, or = b + y, oi = x - a;
			s32 tr = mul31(or, c) - mul31(oi, s), ti = mul31(or, s) + mul31(oi, c);
			s32 r0 = er + tr, i0 = ei + ti, r1 = er - tr, i1 = ti - ei;	/* bin k and bin 256 - k */
			m[l] |= (r0 ^ r0 >> 31) | (i0 ^ i0 >> 31) | (r1 ^ r1 >> 31) | (i1 ^ i1 >> 31);
			re[k][l] = r0; im[k][l] = i0; if (k) { re[n][l] = r1; im[n][l] = i1; } else { pw[256][l] = r1; pw[0][l] = i1; }
		}
	}
	s32 n2[32], t[2][32];
	LANES { n2[l] = m[l] ? __builtin_clz(m[l]) - 2 : 20; n2[l] = n2[l] < 0 ? 0 : n2[l] > 20 ? 20 : n2[l]; u[l] = 13 + 2 * n2[l]; }
	LANES { t[0][l] = pw[256][l]; t[1][l] = pw[0][l]; }
#define PW(o, a, b) LANES { s32 r = (u32)(a)[l] << n2[l], i = (u32)(b)[l] << n2[l]; pw[o][l] = mul31(r, r) + mul31(i, i); }
	for (int k = 0; k < 256; k++) PW(k, re[k], im[k])
	PW(256, t[0], t[1])
}

void mel_s32(const s32 (*pw)[32], const s32 *u, const s32 *w, const u16 *band, int nmel, const s16 *lg, s16 *y, int ldy)
{
	for (int b = 0; b < nmel; b++) {
		s32 e[32]; int k0 = band[2 * b], n = band[2 * b + 1];
		LANES e[l] = u[l] >= 24 ? 1 << (u[l] - 24) : 0;			/* the 2^-24 of the original log(x + 2^-24) */
		for (int k = 0; k < n; k++, w++) LANES e[l] += mul31(pw[k0 + k][l], *w);
		LANES {
			u32 v = e[l] > 0 ? e[l] : 1; int z = __builtin_clz(v); v <<= z;
			int i = v >> 23 & 255, f = v >> 15 & 255;
			y[l * ldy + b] = sat16((31 - z - u[l]) * 1024 + lg[i] + ((lg[256 + i] * f + 128) >> 8));	/* log2 in Q10 */
		}
	}
}

void norm_s16(const s16 *x, int ldx, int m, int n, const s16 *mean, const s16 *mul, s16 *y)
{
	for (int i = 0; i < m; i++, x += ldx, y += n) for (int c = 0; c < n; c++) y[c] = sat16(rshr(sat16(x[c] - mean[c]) * mul[c], 12));
}

void lstm_s16(const s16 *g, int n, int cq, const s16 *sig, s16 *c, s16 *h)
{
	const s16 *in = g, *fo = g + n, *a = g + 2 * n, *o = g + 3 * n;		/* gates in Q11, the cell in Q(cq), h in Q15 */
	for (int i = 0; i < n; i++) {
		s32 ta = lut(sig, sat16(a[i] * 2)) * 2 - 32768, tc;			/* tanh(x) = 2 sigmoid(2x) - 1 */
		c[i] = sat16(((c[i] * lut(sig, fo[i]) + 16384) >> 15) + rshr((lut(sig, in[i]) * sat16(ta) + 16384) >> 15, 15 - cq));
		tc = lut(sig, sat16(c[i] * (1 << (12 - cq)))) * 2 - 32768;
		h[i] = (lut(sig, o[i]) * sat16(tc) + 16384) >> 15;
	}
}
