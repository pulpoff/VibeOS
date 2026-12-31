/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ops.h: the hot integer operations of the engine, one small function each.  Every rule is exact (>> of a negative
 * number rounds down, as vasr does), so a vector version must give the same bits.  Pointers are 128-byte aligned unless
 * noted.  Vector lengths n are multiples of 128 elements unless noted. */
#ifndef OPS_H
#define OPS_H
#include <stdint.h>
#include <stddef.h>

/* scalar floats: add, subtract and multiply only, so that every machine gets the same bits (the forms of stt/ops.h) */
static inline float f_of(uint32_t i) { union { uint32_t i; float f; } u = { .i = i }; return u.f; }
static inline uint32_t i_of(float f) { union { float f; uint32_t i; } u = { .f = f }; return u.i; }
static inline float rsqrt(float v) { float y = f_of(0x5f3759df - (i_of(v) >> 1)); for (int i = 0; i < 3; i++) y = y * (1.5f - 0.5f * v * y * y); return y; }
static inline float rcp(float v) { float y = f_of(0x7ef311c7 - i_of(v)); for (int i = 0; i < 3; i++) y = y * (2.0f - v * y); return y; }
static inline int split15(float f, int *r) { uint32_t i = i_of(f); int t = 14 - ((int)(i >> 23 & 255) - 127); *r = ((i & 0x7fffff) | 0x800000) >> 9; if (t < 0) { t = 0; *r = 32767; } if (t > 30) { t = 30; *r = 0; } return t; }
/* sigmoid table: 256 values, then 256 steps, over Q11 */
static inline int lut(const int16_t *t, int16_t x) { int i = (x + 32768) >> 8; return t[i] + ((t[256 + i] * (x & 255) + 128) >> 8); }

/* ---- the same rules as in stt/ops.h: v_... of ops_hvx.h fit unchanged */
int maxabs_s16(const int16_t *x, int n);					/* 32768 becomes 32767 */
int32_t quant_s16_s8(const int16_t *x, int n, int R, int e, int8_t *a);		/* a = sat8(rshr(rnd15(x * R), e)); returns the sum */
void swish_s16(const int16_t *x, int n, int shl, const int16_t *sig, int16_t *y);	/* y = rnd15(x * sigmoid(sat16(x << shl))) */
/* rows by eight (missing ones 0), one word of each in turn: a[r][j*4+b] -> o[(r/8)*8*k + 32*j + 4*(r%8) + b];
 * a row alone in its eight stays plain */
void pack8(const int8_t *a, int lda, int m, int k, int8_t *o);

/* ---- 4-bit panel: 32 outputs of a matrix with K inputs (K a multiple of 128).  In vectors of 128 bytes:
 *   [0]                 32 words: output multiplier M[c], 0..65535 (low halfword; the high halfword is 0)
 *   [1 .. G/4]          int8 group scales, G = K/32: group g, column c at byte 128*(g/4) + 64*((g%4)/2) + 2*c + g%2
 *                       (vunpack.b gives two vectors whose word c holds groups g%4 = 0,1 and 2,3 as halfwords)
 *   [1+G/4 .. +K/8]     weights: vector v holds inputs 8v..8v+3 in the low nibbles and 8v+4..8v+7 in the high nibbles,
 *                       input 8v+i (or 8v+4+i) of column c in byte 4*c + i, stored as w+8
 * out[r*stride+c] = ( sum_g scale[g][c] * ( sum_{i in g} (w[c][i]+8)*a[r][i] - 8*gsum[r][g] ) * M[c] ) >> 16
 * p8: rows from pack8; gsum[r*G+g] = sum of the 32 inputs of group g.  No sum exceeds 31 bits. */
#define PANEL_BYTES(K) (128 * (1 + (K) / 128 + (K) / 8))
void panel_q4(const int8_t *p8, const int32_t *gsum, int rows, int K, const uint8_t *panel, int32_t *out, int stride);
/* the same for N outputs, panel after panel */
void panels_q4(const int8_t *p8, const int32_t *gsum, int rows, int K, const uint8_t *panels, int N, int32_t *out, int stride, int unit, int units);
/* 32 numbers of scale_s32_s16 */
void scale32(const int32_t *x, int16_t *y, int l, uint32_t m);
int any_above(const int32_t *x, int32_t t);	/* one of 32 larger than t? */
/* one row of 4-bit weights in reading order: 16 bytes per group of 32 inputs, inputs 8v+i low and 8v+4+i high nibble of byte
 * 4*v + i, stored as w+8.  out[g] = sum over group g of (w+8) * a, plain inputs (not packed) */
void row_q4(const int8_t *a, const uint8_t *w, int G, int32_t *out);
void group_sums(const int8_t *a, int K, int32_t *gsum);

uint32_t maxabs_s32(const int32_t *x, int n);
/* y = sat16( ((( l>=0 ? x<<l : x>>-l ) * m >> 16) + 8192) >> 14 ), m 0..65535: any factor f = m * 2^(l-30) */
void scale_s32_s16(const int32_t *x, int16_t *y, int n, int l, uint32_t m);
/* sum of x*x >> 10 */
uint32_t sumsq_s16(const int16_t *x, int n);
/* z = sat16((x*y*2 + 32768) >> 16) */
void mulq15_s16(const int16_t *x, const int16_t *y, int16_t *z, int n);
/* z = sat16((x*y + 2048) >> 12) */
void mulr12_s16(const int16_t *x, const int16_t *y, int16_t *z, int n);
/* z = x*y */
void mulw_s16(const int16_t *x, const int16_t *y, int32_t *z, int n);
/* X += (y*m + (1<<(s-1))) >> s, s 1..30, m 0..32767 */
void accum_s32(int32_t *X, const int16_t *y, int n, int m, int s);
/* out = sum_{j<7} (g[j][i]*w[j*n+i]) * m[j] >> 16 (each product shifted on its own) */
void fir_s16(const int16_t *const g[7], const int16_t *w, const uint16_t m[7], int32_t *out, int n);
/* one head of 128: y[i] = (x[i]*c[i] - x[i+64]*s[i] + 2^14) >> 15, y[i+64] = (x[i+64]*c[i] + x[i]*s[i] + 2^14) >> 15; sat16 */
void rope_s16(const int16_t *x, const int16_t *cs, int16_t *y);
/* position tables: complex product of two table rows, 64 values, same rounding */
void rope_row(const int16_t *hi, const int16_t *lo, int16_t *cs);

/* attention.  K cache: per head blocks of 32 tokens, 128 x 32 bytes, key value + 128, dimension d of token t in byte
 * (d/4)*128 + (t%32)*4 + d%4.  scale[t]: 0..65535 (one halfword per token).
 * out[r*32+t] = ((sum_d q[r][d]*k[t][d]) << 9) * scale[t] >> 16 */
void scores_block(const int8_t *q, const int32_t *qsum, int rows, const uint8_t *k, const uint16_t *scale, int32_t *out);
/* p[t] = exp(-(mx - s[t]) * factor) in Q15, mx = largest s.  d = min(65535, (mx - s) >> sh); z = min(65535, d*m >> 15);
 * p = tab[z>>8] - ((tab[z>>8] - tab[(z>>8)+1]) * (z&255) >> 8); returns the sum of p.  n: multiple of 32 */
uint32_t softmax_s16(const int32_t *s, int n, int sh, uint32_t m, const int16_t *tab, int16_t *p);
/* w = ((p*vs >> 14) + 1) >> 1 (vs = value scale of each token); returns the sum, *mx the largest */
uint32_t weigh_s16(const int16_t *p, const uint16_t *vs, uint16_t *w, int n, uint32_t *mx);
/* w = min(16383, ((w*m >> (sh-1)) + 1) >> 1), sh 1..31; hi = w >> 7, lo = w & 127; returns the new sum */
uint32_t split_u14(const uint16_t *w, int n, uint32_t m, int sh, int8_t *hi, int8_t *lo);
/* V cache: per head and per 32 dimensions a run of vectors, value + 128 of token t, dimension d in byte (t/4)*128 + d*4 + t%4.
 * out[r*32+d] = 128 * sum hi*v + sum lo*v over n tokens (multiple of 32); wsum = sum of the 14-bit weights */
/* the weights of four queries side by side: for every four tokens the high parts of query 0..3, then the low parts; those of query q begin at q * step */
void weave(const int8_t *hi, const int8_t *lo, size_t step, int n, int8_t *w);
/* four queries over n tokens of 32 dimensions each: out[q] += the sum of (128 hi + lo) * v */
void values_four(const int8_t *w, int n, const uint8_t *v, int32_t *const out[4]);
void values_block(const int8_t *hi, const int8_t *lo, uint32_t wsum, int n, const uint8_t *v, int32_t *out);
/* ---- the eye.  8-bit weights, groups of eight outputs: w[N / 8][K / 4][8][4].  out[r * stride + c] = (sum of w[c][i] * a[r][i]) * M[c] >> 16;
 * S[c] = 128 * the sum of w[c][..].  N a multiple of 32, K of 128; two units share the outputs and meet inside */
void product8(const int8_t *a, int rows, int K, const uint32_t *M, const int32_t *S, const int8_t *w, int N, int32_t *out, int stride, int again, int unit, int units);	/* again: the same rows as in the call before */
/* y = sum over nine rows of rnd15(k[j * n + i] * x[j][i]); the kernel's nine numbers never add up to more than 1 */
void conv9_s16(const int16_t *const x[9], const int16_t *k, int16_t *y, int n);
/* as scores_block, for heads of 64 and rows (a multiple of 4) of queries one behind the other */
void scores64(const int8_t *q, const int32_t *qsum, int rows, const uint8_t *k, const uint16_t *scale, int32_t *out);
/* one-bit first look at the output table (signs.c): for each token, sum over its 512 groups of four inputs of (+-a +-a +-a +-a) >> 1,
 * added with saturation in 16 bits, times factor >> 16.  The 64 largest tokens, best first (equal ones: the lower number first) */
enum { LOOK = 64 };
void first_look(const int8_t *a, const uint8_t *signs, const uint16_t *factor, int blocks, int32_t id[LOOK]);
/* the drafter: y = c0 * x0 + c1 * x1, c0 = sat16((base[i] * f[0] + kc[i / 16] * f[1] + 2^14) >> 15), c1 the same from base + n, kc + 128, f[2], f[3];
 * x1 NULL: only the first */
void dconv_s16(const int16_t *x0, const int16_t *x1, const int16_t *base, const int16_t *kc, const int f[4], int32_t *y, int n);
void shift_s32(int32_t *x, int n, int s);		/* x >>= s */
int32_t max_s32(const int32_t *x, int n);
/* out[c] = sum of ((p[i] * h[i] + 128) >> 8) * s[id[c]][i] over 256 places */
void follow16(const int8_t *p, const int16_t *h, const int8_t *s, const int32_t id[16], int32_t out[16]);
#endif
