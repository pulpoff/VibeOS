/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ops.h: the hot operations of the speech engine. Integer only (layernorm takes one scalar float inverse square root a row).
 * Vector widths: matrices come as panels of 32 output columns; every other length n is a multiple of 16.
 * Fixed rules: rnd15(p) = (p + 2^14) >> 15, sat16/sat32 clamp, >> is arithmetic, tables are 256 values then 256 steps. */
#pragma once
#include <stdint.h>
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF	/* gcc: -ffp-contract=off */
#endif
typedef int8_t s8; typedef uint8_t u8; typedef int16_t s16; typedef uint16_t u16; typedef int32_t s32; typedef uint32_t u32; typedef int64_t s64;
typedef struct { s32 corr; s16 r, sh; } rowq;		/* one matrix row: 128 x sum of its bytes, factor r / 2^(15 + sh) after the fixed shift */

/* the few scalar floats: only add, subtract, multiply, so every machine gets the same bits (no libm, no divide, no fused multiply-add) */
static inline float f_of(uint32_t i) { union { uint32_t i; float f; } u = { .i = i }; return u.f; }
static inline uint32_t i_of(float f) { union { float f; uint32_t i; } u = { .f = f }; return u.i; }
static inline float rsqrt(float v) { float y = f_of(0x5f3759df - (i_of(v) >> 1)); int i; for (i = 0; i < 3; i++) y = y * (1.5f - 0.5f * v * y * y); return y; }
static inline float rcp(float v) { float y = f_of(0x7ef311c7 - i_of(v)); int i; for (i = 0; i < 3; i++) y = y * (2.0f - v * y); return y; }	/* v > 0 */
/* f = r / 2^t with r in 2^14 .. 2^15; returns t, at least 0 */
static inline int split15(float f, int *r) { uint32_t i = i_of(f); int t = 14 - ((int)(i >> 23 & 255) - 127); *r = ((i & 0x7fffff) | 0x800000) >> 9; if (t < 0) { t = 0; *r = 32767; } if (t > 30) { t = 30; *r = 0; } return t; }

int  maxabs_s16(const s16 *x, int n);						/* largest |x|, 32768 becomes 32767 */
s32  quant_s16_s8(const s16 *x, int n, int R, int e, s8 *a);			/* a = sat8(rshr(rnd15(x * R), e)), returns the sum of a */
s32  rest_s16_s8(const s16 *x, int n, int R, int e, const s8 *a, s8 *b);		/* b = sat8(rnd15(x * R) - (a << e)): what quant_s16_s8 rounded away, 2^e times finer */
void pack8(const s8 *a, int lda, int m, int k, s8 *o);				/* a[m][k] as matmul_p8 likes it: every eight rows begin at a multiple of 8 k */
void matmul_p8(const s8 *p, int m, int k, const u8 *w, s32 *acc, const u8 *next);	/* acc[m][32] = p[m][k] x w[k/4][32][4]; k a multiple of 4; next: the panel after this one, or 0 */
#define soon(p, n) ((void)(p), (void)(n))					/* n bytes from p on will be read next */
/* y = sat16(rshr(rnd15(((acc - corr) << 4) * rnd15(mul * r)), sh) + bias); the inputs of a row stay under 2^26, so << 4 fits */
void requant_s32_s16(const s32 *acc, int m, const rowq *q, const s16 *mul, const s32 *bias, s16 *y, int ldy);
/* y += rshr(rnd15(((acc - corr) << 8) * rnd15(mul * r)), sh); for K <= 128, sums under 2^21 */
void requant_add_s32(const s32 *acc, int m, const rowq *q, const s16 *mul, s32 *y, int ldy);
void layernorm_s16(const s16 *x, int n, const s16 *g, const s32 *b, float eps, int sh, s16 *y);
void swish_s16(const s16 *x, int n, int shl, const s16 *sig, s16 *y);		/* y = x * sigmoid(x), y in the format of x */
void glu_s16(const s16 *a, const s16 *g, int n, const s16 *sig, s16 *y);		/* y = a * sigmoid(g), g in Q11 */
void softmax_s32(const s32 *x, int n, const s16 *ex, s8 *p, s8 *q, s32 *sum);	/* x in Q12; p + q/128 = 127 * exp(x - max); sum[0], sum[1] of p and q */
void dwconv_s16(const s16 *const *x, const s16 *w, const s32 *b, int n, int sh, s16 *y);	/* 9 taps: x[0..8][n], w[9][n] */
void conv0_s16(const s16 *x, const s16 *w, const s32 *b, int n, int sh, s16 *y);	/* 9 scalars times w[9][n], then relu */
void add_s16(const s16 *a, const s16 *b, int n, s16 *y);				/* saturating */
void relu_s16(s16 *x, int n);
void pack_k_u8(const s8 *a, int lda, int m, int k, u8 *w);			/* rows of a become columns: w[m/32][k/4][32][4] + 128 */
void maxabs_cols_s16(const s16 *x, int ldx, int m, int n, s16 *mx);		/* largest |x| of every column */
void pack_v_u8(const s16 *v, int ldv, int m, int n, const s16 *R, int e, u8 *w, int up);	/* v[m][n] becomes w[n/32][m/4][32][4] + 128, columns scaled by R; m filled up to a multiple of up */
int  argmax_s16(const s16 *x, int n);						/* first largest */
/* front end, 32 frames side by side: every array is [..][32], one frame a lane */
void fft256_s32(s32 (*re)[32], s32 (*im)[32], const s32 *tw);			/* 256 complex points, halved at every stage, input in bit-reversed order */
void split_s32(s32 (*re)[32], s32 (*im)[32], const s32 *tw, s32 (*pw)[32], s32 *u);	/* power of the 257 bins of the real transform */
void mel_s32(const s32 (*pw)[32], const s32 *u, const s32 *w, const u16 *band, int nmel, const s16 *lg, s16 *y, int ldy);
void norm_s16(const s16 *x, int ldx, int m, int n, const s16 *mean, const s16 *mul, s16 *y);
void lstm_s16(const s16 *g, int n, int cq, const s16 *sig, s16 *c, s16 *h);
