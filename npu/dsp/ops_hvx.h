/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ops_hvx.h: the operations of stt/ops.h for HVX v65 with 128-byte vectors, bit for bit the numbers of ops.c */
#pragma once
#include <hexagon_types.h>
#include <hexagon_protos.h>
#include <hvx_hexagon_protos.h>
typedef HVX_Vector V; typedef HVX_VectorPair W; typedef HVX_VectorPred Q;
#define LO Q6_V_lo_W
#define HI Q6_V_hi_W
#define LD(p) (*(const HVX_UVector *)(p))
#define ST(p, v) (*(HVX_UVector *)(p) = (v))
#define SPH(x) Q6_Vh_vsplat_R(x)
#define SPW(x) Q6_V_vsplat_R(x)
#define MULR(a, b) Q6_Vh_vmpy_VhVh_s1_rnd_sat(a, b)	/* (a b + 2^14) >> 15 */

static inline void stn(void *a, V v, int n)	/* exactly n bytes, 1 to 128, any address */
{
	int off = (int)a & 127; V *p = (V *)((int)a & ~127); Q r;
	if (!off && n == 128) { *p = v; return; }
	v = Q6_V_vlalign_VVR(v, v, off);
	if (off + n > 128) { Q6_vmem_QRIV(Q6_Q_vsetq_R(off + n - 128), p + 1, v); r = Q6_Q_vsetq2_R(128); } else r = Q6_Q_vsetq2_R(off + n);
	Q6_vmem_QnRIV(Q6_Q_or_QQn(Q6_Q_vsetq_R(off), r), p, v);
}
static inline V first(V v, int n) { return n >= 128 ? v : Q6_V_vmux_QVV(Q6_Q_vsetq_R(n), v, Q6_V_vzero()); }	/* n bytes, then zeros */
static inline s32 sumw(V v) { for (int s = 64; s > 2; s >>= 1) v = Q6_Vw_vadd_VwVw(v, Q6_V_vror_VR(v, s)); return Q6_R_vextract_VR(v, 0); }
static inline s32 maxw(V v) { for (int s = 64; s > 2; s >>= 1) v = Q6_Vw_vmax_VwVw(v, Q6_V_vror_VR(v, s)); return Q6_R_vextract_VR(v, 0); }
static inline s32 maxh(V v) { for (int s = 64; s > 1; s >>= 1) v = Q6_Vh_vmax_VhVh(v, Q6_V_vror_VR(v, s)); return (s16)Q6_R_vextract_VR(v, 0); }
static inline V rshw(V v, int s) { return Q6_Vw_vasr_VwR(Q6_Vw_vadd_VwVw(v, SPW(1 << s >> 1)), s); }
static inline V rshh(V v, int s) { return Q6_Vh_vasr_VhR(Q6_Vh_vadd_VhVh(v, SPH(1 << s >> 1)), s); }
static inline W deal2(const s32 *b) { return Q6_W_vdeal_VVR(LD(b + 32), LD(b), -4); }	/* 64 words: even ones low, odd ones high, as vmpy leaves them */

static int v_maxabs_s16(const s16 *x, int n)
{
	V m = Q6_V_vzero();
	for (int i = 0; i < n; i += 64) m = Q6_Vh_vmax_VhVh(m, first(Q6_Vh_vabs_Vh_sat(LD(x + i)), 2 * (n - i)));
	return maxh(m);
}

static s32 v_quant_s16_s8(const s16 *x, int n, int R, int e, s8 *a)
{
	V r = SPH(R), hi = SPH(127), lo = SPH(-127), s = Q6_V_vzero();
	for (int i = 0; i < n; i += 128) {
		V p = rshh(MULR(first(LD(x + i), 2 * (n - i)), r), e), q = n - i > 64 ? rshh(MULR(first(LD(x + i + 64), 2 * (n - i - 64)), r), e) : Q6_V_vzero();
		p = Q6_Vh_vmax_VhVh(Q6_Vh_vmin_VhVh(p, hi), lo); q = Q6_Vh_vmax_VhVh(Q6_Vh_vmin_VhVh(q, hi), lo);
		s = Q6_Vw_vdmpyacc_VwVhRb(Q6_Vw_vdmpyacc_VwVhRb(s, p, 0x01010101), q, 0x01010101);
		stn(a + i, Q6_Vb_vpacke_VhVh(q, p), n - i < 128 ? n - i : 128);
	}
	return sumw(s);
}

static s32 v_rest_s16_s8(const s16 *x, int n, int R, int e, const s8 *a, s8 *b)
{
	V r = SPH(R), hi = SPH(127), lo = SPH(-127), s = Q6_V_vzero();
	for (int i = 0; i < n; i += 128) {
		W o = Q6_Wh_vunpack_Vb(LD(a + i));
		V p = Q6_Vh_vsub_VhVh(MULR(LD(x + i), r), Q6_Vh_vasl_VhR(LO(o), e)), q = Q6_Vh_vsub_VhVh(MULR(LD(x + i + 64), r), Q6_Vh_vasl_VhR(HI(o), e));
		p = first(p, 2 * (n - i)); q = n - i > 64 ? first(q, 2 * (n - i - 64)) : Q6_V_vzero();
		p = Q6_Vh_vmax_VhVh(Q6_Vh_vmin_VhVh(p, hi), lo); q = Q6_Vh_vmax_VhVh(Q6_Vh_vmin_VhVh(q, hi), lo);
		s = Q6_Vw_vdmpyacc_VwVhRb(Q6_Vw_vdmpyacc_VwVhRb(s, p, 0x01010101), q, 0x01010101);
		stn(b + i, Q6_Vb_vpacke_VhVh(q, p), n - i < 128 ? n - i : 128);
	}
	return sumw(s);
}

/* ---- matrix product: rows packed by eight, one word of each in turn; k a multiple of 8. Reads 128 bytes past both inputs. */
static void pack8(const s8 *a, int lda, int m, int k, s8 *o)	/* may write up to 1 KB past the end */
{
	for (int i = 0; i < m; i += 8, o += 8 * k) for (int c = 0; c < k; c += 128) {
		V r[8]; W x, y, z, w, p, q; HVX_UVector *d = (HVX_UVector *)(o + 8 * c);
		for (int j = 0; j < 8; j++) r[j] = i + j < m ? LD(a + (i + j) * lda + c) : Q6_V_vzero();
		x = Q6_W_vshuff_VVR(r[4], r[0], -4); y = Q6_W_vshuff_VVR(r[5], r[1], -4); z = Q6_W_vshuff_VVR(r[6], r[2], -4); w = Q6_W_vshuff_VVR(r[7], r[3], -4);
		p = Q6_W_vshuff_VVR(LO(z), LO(x), -4); q = Q6_W_vshuff_VVR(LO(w), LO(y), -4);
		x = Q6_W_vshuff_VVR(HI(z), HI(x), -4); y = Q6_W_vshuff_VVR(HI(w), HI(y), -4);
		z = Q6_W_vshuff_VVR(LO(q), LO(p), -4); d[0] = LO(z); d[1] = HI(z); z = Q6_W_vshuff_VVR(HI(q), HI(p), -4); d[2] = LO(z); d[3] = HI(z);
		z = Q6_W_vshuff_VVR(LO(y), LO(x), -4); d[4] = LO(z); d[5] = HI(z); z = Q6_W_vshuff_VVR(HI(y), HI(x), -4); d[6] = LO(z); d[7] = HI(z);
	}
}
static inline void l2f(const void *p, u32 bytes) { asm volatile("l2fetch(%0, %1)" : : "r"(p), "r"(128ull << 32 | 128ull << 16 | (bytes + 127) / 128)); }	/* up to 32 MB in lines of 128 */

/* 1024 multiply-adds in 4 packets. The weights go through two registers in turn, loaded two packets before use: a value
 * used in the packet that loads it costs two stall cycles. */
#define P4(v, w) \
	"	{ v0.w += vrmpy(" v ".ub, r4.b); v1.w += vrmpy(" v ".ub, r5.b); r5:4 = memd(%[a]++#8) }\n" \
	"	{ v2.w += vrmpy(" v ".ub, r6.b); v3.w += vrmpy(" v ".ub, r7.b); r7:6 = memd(%[a]++#8); " w " = vmem(%[b]++#1) }\n" \
	"	{ v4.w += vrmpy(" v ".ub, r8.b); v5.w += vrmpy(" v ".ub, r9.b); r9:8 = memd(%[a]++#8) }\n" \
	"	{ v6.w += vrmpy(" v ".ub, r10.b); v7.w += vrmpy(" v ".ub, r11.b); r11:10 = memd(%[a]++#8); dcfetch(%[a]+#512) }"
static void kern8(const s8 *a, const u8 *b, s32 *c, u32 k)
{
	asm volatile(
		"	{ v0 = #0; v1 = #0; r5:4 = memd(%[a]++#8) }\n"
		"	{ v2 = #0; v3 = #0; r7:6 = memd(%[a]++#8) }\n"
		"	{ v4 = #0; v5 = #0; r9:8 = memd(%[a]++#8); v16 = vmem(%[b]++#1) }\n"
		"	{ v6 = #0; v7 = #0; r11:10 = memd(%[a]++#8); loop0(1f, %[q]) }\n"
		"	.p2align 5\n"
		"1:\n" P4("v16", "v17") "\n" P4("v17", "v16") ":endloop0\n"
		"	{ vmem(%[c]++#1) = v0 }\n	{ vmem(%[c]++#1) = v1 }\n	{ vmem(%[c]++#1) = v2 }\n	{ vmem(%[c]++#1) = v3 }\n"
		"	{ vmem(%[c]++#1) = v4 }\n	{ vmem(%[c]++#1) = v5 }\n	{ vmem(%[c]++#1) = v6 }\n	{ vmem(%[c]++#1) = v7 }\n"
		: [a] "+r"(a), [b] "+r"(b), [c] "+r"(c) : [q] "r"(k / 8)
		: "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v16", "v17", "lc0", "sa0", "memory");
}
/* acc[m rounded up to 8][32]; next = weights wanted after these, fetched meanwhile, or 0 */
static void matmul_p8(const s8 *p, int m, int k, const u8 *w, s32 *acc, const u8 *next)
{
	u32 piece = (32 * k * 8 / ((m + 7) & ~7) + 127) & ~127u;
	for (int i = 0; i < m; i += 8, p += 8 * k, acc += 256) {
		if (next) { l2f(next, piece); next += piece; }
		kern8(p, w, acc, k);
	}
}

static inline V rowmul(V mul, const rowq *q)	/* the 32 column factors times the row's, each in the upper half of its word */
{
	return Q6_Vw_vasl_VwR(LO(Q6_Ww_vunpack_Vh(Q6_Vh_vmpy_VhRh_s1_rnd_sat(mul, q->r * 0x10001))), 16);
}
static void v_requant_s32_s16(const s32 *acc, int m, const rowq *q, const s16 *mul, const s32 *bias, s16 *y, int ldy)
{
	V mu = LD(mul), b = LD(bias);
	for (int i = 0; i < m; i++, acc += 32, y += ldy, q++) {
		V p = Q6_Vw_vmpyo_VwVh_s1_rnd_sat(Q6_Vw_vasl_VwR(Q6_Vw_vsub_VwVw(LD(acc), SPW(q->corr)), 4), rowmul(mu, q));
		p = Q6_Vw_vadd_VwVw(rshw(p, q->sh), b);
		stn(y, Q6_Vh_vpack_VwVw_sat(p, p), 64);
	}
}
static void v_requant_add_s32(const s32 *acc, int m, const rowq *q, const s16 *mul, s32 *y, int ldy)
{
	V mu = LD(mul);
	for (int i = 0; i < m; i++, acc += 32, y += ldy, q++) {
		V p = Q6_Vw_vmpyo_VwVh_s1_rnd_sat(Q6_Vw_vasl_VwR(Q6_Vw_vsub_VwVw(LD(acc), SPW(q->corr)), 8), rowmul(mu, q));
		ST(y, Q6_Vw_vadd_VwVw(LD(y), rshw(p, q->sh)));
	}
}

/* ---- rows of a multiple of 64 */
static void v_layernorm_s16(const s16 *x, int n, const s16 *g, const s32 *b, float eps, int sh, s16 *y)
{
	V s = Q6_V_vzero(), hi = s, lo = s, m, low = SPW(32767), rr; int r, t, lg = __builtin_ctz(n);
	for (int i = 0; i < n; i += 64) s = Q6_Vw_vdmpyacc_VwVhRb(s, LD(x + i), 0x01010101);
	m = SPH((sumw(s) + n / 2) >> lg);
	for (int i = 0; i < n; i += 64) {
		V d = Q6_Vh_vsub_VhVh_sat(LD(x + i), m); W p = Q6_Ww_vmpy_VhVh(d, d);
		hi = Q6_Vw_vadd_VwVw(hi, Q6_Vw_vadd_VwVw(Q6_Vw_vasr_VwR(LO(p), 15), Q6_Vw_vasr_VwR(HI(p), 15)));
		lo = Q6_Vw_vadd_VwVw(lo, Q6_Vw_vadd_VwVw(Q6_V_vand_VV(LO(p), low), Q6_V_vand_VV(HI(p), low)));
	}
	t = split15(1024 * rsqrt(((float)sumw(hi) * 32768 + (float)sumw(lo)) * f_of((127 - lg) << 23) + eps), &r);
	rr = SPH(r);
	for (int i = 0; i < n; i += 64) {
		W p = Q6_Ww_vmpy_VhVh(Q6_Vh_vsub_VhVh_sat(LD(x + i), m), rr), o = deal2(b + i);
		V u = Q6_Vh_vsat_VwVw(rshw(HI(p), t), rshw(LO(p), t));
		p = Q6_Ww_vmpy_VhVh(u, LD(g + i));
		ST(y + i, Q6_Vh_vsat_VwVw(Q6_Vw_vadd_VwVw(rshw(HI(p), sh), HI(o)), Q6_Vw_vadd_VwVw(rshw(LO(p), sh), LO(o))));
	}
}

typedef struct { V v[8]; } lut_t;	/* 256 values, 256 steps, ready for vlut16 */
static inline void lut_load(lut_t *t, const s16 *s) { for (int i = 0; i < 8; i++) t->v[i] = Q6_Vh_vshuff_Vh(LD(s + 64 * i)); }
static inline W lut16(V idx, const V *t)
{
	W r = Q6_Wh_vlut16_VbVhR(idx, t[0], 0);
#define L(k) r = Q6_Wh_vlut16or_WhVbVhR(r, idx, t[k >> 2], k);
	L(1) L(2) L(3) L(4) L(5) L(6) L(7) L(8) L(9) L(10) L(11) L(12) L(13) L(14) L(15)
#undef L
	return r;
}
static inline W lut_s16(const lut_t *t, V a, V b)	/* the table with interpolation, for two vectors of 16-bit numbers */
{
	V top = SPH(0x8080), f = SPH(0x7f80), i = Q6_Vb_vshuffo_VbVb(Q6_V_vxor_VV(b, top), Q6_V_vxor_VV(a, top));
	W v = lut16(i, t->v), d = lut16(i, t->v + 4);
	return Q6_W_vcombine_VV(Q6_Vh_vadd_VhVh(HI(v), MULR(HI(d), Q6_V_vand_VV(Q6_Vh_vasl_VhR(b, 7), f))),
				Q6_Vh_vadd_VhVh(LO(v), MULR(LO(d), Q6_V_vand_VV(Q6_Vh_vasl_VhR(a, 7), f))));
}
static void v_swish_s16(const s16 *x, int n, int shl, const s16 *sig, s16 *y)
{
	lut_t t; lut_load(&t, sig);
	for (int i = 0; i < n; i += 128) {
		V a = LD(x + i), b = LD(x + i + 64), p = a, q = b; W s;
		for (int k = 0; k < shl; k++) p = Q6_Vh_vadd_VhVh_sat(p, p), q = Q6_Vh_vadd_VhVh_sat(q, q);
		s = lut_s16(&t, p, q); ST(y + i, MULR(a, LO(s))); if (n - i > 64) ST(y + i + 64, MULR(b, HI(s)));
	}
}
static void v_glu_s16(const s16 *a, const s16 *g, int n, const s16 *sig, s16 *y)
{
	lut_t t; lut_load(&t, sig);
	for (int i = 0; i < n; i += 128) {
		W s = lut_s16(&t, LD(g + i), LD(g + i + 64)); V p = MULR(LD(a + i), LO(s)), q = MULR(LD(a + i + 64), HI(s));
		ST(y + i, p); if (n - i > 64) ST(y + i + 64, q);
	}
}
static void v_softmax_s32(const s32 *x, int n, const s16 *ex, s8 *p, s8 *r, s32 *sum)	/* n a multiple of 32 */
{
	lut_t t; V m = LD(x), s = Q6_V_vzero(), s1 = s, f = SPH(0x7f00); lut_load(&t, ex);
	for (int i = 32; i < n; i += 32) m = Q6_Vw_vmax_VwVw(m, LD(x + i));
	m = SPW(maxw(m));
#define D(o) Q6_Vh_vpack_VwVw_sat(Q6_Vw_vasr_VwR(Q6_Vw_vsub_VwVw_sat(m, LD(x + i + o + 32)), 1), Q6_Vw_vasr_VwR(Q6_Vw_vsub_VwVw_sat(m, LD(x + i + o)), 1))
	for (int i = 0; i < n; i += 128) {
		V a = D(0), b = D(64), u, v; W h, d;
		V idx = Q6_Vb_vshuffo_VbVb(Q6_Vh_vasl_VhR(b, 1), Q6_Vh_vasl_VhR(a, 1));
		h = lut16(idx, t.v); d = lut16(idx, t.v + 4);
		u = Q6_Vh_vadd_VhVh(LO(h), MULR(LO(d), Q6_V_vand_VV(Q6_Vh_vasl_VhR(a, 8), f))); v = Q6_Vh_vadd_VhVh(HI(h), MULR(HI(d), Q6_V_vand_VV(Q6_Vh_vasl_VhR(b, 8), f)));
		u = first(Q6_Vh_vmpy_VhRh_s1_rnd_sat(u, 16256 * 0x10001), 2 * (n - i)); v = n - i > 64 ? first(Q6_Vh_vmpy_VhRh_s1_rnd_sat(v, 16256 * 0x10001), 2 * (n - i - 64)) : Q6_V_vzero();
		V u1 = rshh(u, 7), v1 = rshh(v, 7);
		u = Q6_Vh_vsub_VhVh(u, Q6_Vh_vasl_VhR(u1, 7)); v = Q6_Vh_vsub_VhVh(v, Q6_Vh_vasl_VhR(v1, 7));
		s = Q6_Vw_vdmpyacc_VwVhRb(Q6_Vw_vdmpyacc_VwVhRb(s, u1, 0x01010101), v1, 0x01010101);
		s1 = Q6_Vw_vdmpyacc_VwVhRb(Q6_Vw_vdmpyacc_VwVhRb(s1, u, 0x01010101), v, 0x01010101);
		stn(p + i, Q6_Vb_vpacke_VhVh(v1, u1), n - i < 128 ? n - i : 128); stn(r + i, Q6_Vb_vpacke_VhVh(v, u), n - i < 128 ? n - i : 128);
	}
#undef D
	sum[0] = sumw(s); sum[1] = sumw(s1);
}
static void v_dwconv_s16(const s16 *const *x, const s16 *w, const s32 *b, int n, int sh, s16 *y)
{
	for (int i = 0; i < n; i += 64) {
		W s = deal2(b + i);
		for (int k = 0; k < 9; k++) s = Q6_Ww_vmpyacc_WwVhVh(s, LD(x[k] + i), LD(w + k * n + i));
		ST(y + i, Q6_Vh_vsat_VwVw(Q6_Vw_vasr_VwR(HI(s), sh), Q6_Vw_vasr_VwR(LO(s), sh)));
	}
}
static void v_conv0_s16(const s16 *x, const s16 *w, const s32 *b, int n, int sh, s16 *y)
{
	for (int i = 0; i < n; i += 64) {
		W s = deal2(b + i);
		for (int k = 0; k < 9; k++) s = Q6_Ww_vmpyacc_WwVhVh(s, SPH(x[k]), LD(w + k * n + i));
		ST(y + i, Q6_Vh_vmax_VhVh(Q6_Vh_vsat_VwVw(Q6_Vw_vasr_VwR(HI(s), sh), Q6_Vw_vasr_VwR(LO(s), sh)), Q6_V_vzero()));
	}
}
static void v_add_s16(const s16 *a, const s16 *b, int n, s16 *y)
{
	for (int i = 0; i < n; i += 64) stn(y + i, Q6_Vh_vadd_VhVh_sat(LD(a + i), LD(b + i)), n - i < 64 ? 2 * (n - i) : 128);
}
static void v_relu_s16(s16 *x, int n) { for (int i = 0; i < n; i += 64) stn(x + i, Q6_Vh_vmax_VhVh(LD(x + i), Q6_V_vzero()), n - i < 64 ? 2 * (n - i) : 128); }

static void v_pack_k_u8(const s8 *a, int lda, int m, int k, u8 *w)
{
	for (int p = 0; p < m; p += 32, w += 32 * k) for (int c = 0; c < 32; c++) {
		const u32 *s = (const u32 *)(a + (p + c) * lda); u32 *d = (u32 *)w + c;
		if (p + c < m) for (int r = 0; r < k / 4; r++, d += 32) *d = *s++ ^ 0x80808080; else for (int r = 0; r < k / 4; r++, d += 32) *d = 0x80808080;
	}
}
static void v_maxabs_cols_s16(const s16 *x, int ldx, int m, int n, s16 *mx)	/* n a multiple of 64 */
{
	for (int c = 0; c < n; c += 64) {
		V v = Q6_V_vzero(); const s16 *p = x + c;
		for (int i = 0; i < m; i++, p += ldx) v = Q6_Vh_vmax_VhVh(v, Q6_Vh_vabs_Vh_sat(LD(p)));
		ST(mx + c, v);
	}
}
static void v_pack_v(const s16 *v, int ldv, int m, int n, const s16 *R, int e, u8 *w, int up)	/* n a multiple of 64; rows filled up to a multiple of up */
{
	int m4 = (m + up - 1) & -up; V hi = SPH(127), lo = SPH(-127), top = SPH(0x8080), t[4];
	for (int p = 0; p < n; p += 64) for (int r = 0; r < m4; r += 4) {
		for (int j = 0; j < 4; j++) t[j] = r + j < m ? Q6_Vh_vmax_VhVh(Q6_Vh_vmin_VhVh(rshh(MULR(LD(v + (r + j) * ldv + p), LD(R + p)), e), hi), lo) : Q6_V_vzero();
		W x = Q6_W_vshuff_VVR(Q6_Vb_vshuffe_VbVb(t[3], t[2]), Q6_Vb_vshuffe_VbVb(t[1], t[0]), -2);
		ST(w + p * m4 + 32 * r, Q6_V_vxor_VV(LO(x), top)); ST(w + (p + 32) * m4 + 32 * r, Q6_V_vxor_VV(HI(x), top));
	}
}
static void v_pack_v_u8(const s16 *v, int ldv, int m, int n, const s16 *R, int e, u8 *w) { v_pack_v(v, ldv, m, n, R, e, w, 4); }
static void v_norm_s16(const s16 *x, int ldx, int m, int n, const s16 *mean, const s16 *mul, s16 *y)
{
	for (int i = 0; i < m; i++, x += ldx, y += n) for (int c = 0; c < n; c += 64) {
		W p = Q6_Ww_vmpy_VhVh(Q6_Vh_vsub_VhVh_sat(LD(x + c), LD(mean + c)), LD(mul + c));
		stn(y + c, Q6_Vh_vsat_VwVw(rshw(HI(p), 12), rshw(LO(p), 12)), n - c < 64 ? 2 * (n - c) : 128);
	}
}

/* ---- front end: 32 frames, one a lane, everything aligned */
static inline V vmul31(V a, V b) { return Q6_Vw_vmpyoacc_VwVwVh_s1_rnd_sat_shift(Q6_Vw_vmpye_VwVuh(a, b), a, b); }
#define VA Q6_Vw_vadd_VwVw
#define VS Q6_Vw_vsub_VwVw
static void v_fft256_s32(s32 (*re)[32], s32 (*im)[32], const s32 *tw)
{
	V *R = (V *)re, *I = (V *)im;
	for (int h = 1; h < 256; h *= 2) for (int j = 0; j < h; j++) {
		V c = SPW(tw[2 * (j * (256 / h))]), s = SPW(tw[2 * (j * (256 / h)) + 1]);
		for (int i = j; i < 256; i += 2 * h) {
			V a = Q6_Vw_vasr_VwR(R[i], 1), b = Q6_Vw_vasr_VwR(I[i], 1), x = R[i + h], y = I[i + h];
			V u = Q6_Vw_vasr_VwR(VS(vmul31(x, c), vmul31(y, s)), 1), v = Q6_Vw_vasr_VwR(VA(vmul31(x, s), vmul31(y, c)), 1);
			R[i] = VA(a, u); I[i] = VA(b, v); R[i + h] = VS(a, u); I[i + h] = VS(b, v);
		}
	}
}
static void v_split_s32(s32 (*re)[32], s32 (*im)[32], const s32 *tw, s32 (*pw)[32], s32 *u)
{
	V *R = (V *)re, *I = (V *)im, *P = (V *)pw, m = Q6_V_vzero(), n2;
#define MG(x) Q6_V_vxor_VV(x, Q6_Vw_vasr_VwR(x, 31))
	for (int k = 0; k <= 128; k++) {
		int n = (256 - k) & 255; V c = SPW(tw[2 * k]), s = SPW(tw[2 * k + 1]);
		V a = Q6_Vw_vasr_VwR(R[k], 2), b = Q6_Vw_vasr_VwR(I[k], 2), x = Q6_Vw_vasr_VwR(R[n], 2), y = Q6_Vw_vasr_VwR(I[n], 2);
		V er = VA(a, x), ei = VS(b, y), or = VA(b, y), oi = VS(x, a), tr = VS(vmul31(or, c), vmul31(oi, s)), ti = VA(vmul31(or, s), vmul31(oi, c));
		V r0 = VA(er, tr), i0 = VA(ei, ti), r1 = VS(er, tr), i1 = VS(ti, ei);
		m = Q6_V_vor_VV(m, Q6_V_vor_VV(Q6_V_vor_VV(MG(r0), MG(i0)), Q6_V_vor_VV(MG(r1), MG(i1))));
		R[k] = r0; I[k] = i0; if (k) { R[n] = r1; I[n] = i1; } else { P[256] = r1; P[0] = i1; }
	}
	n2 = Q6_Vw_vmax_VwVw(Q6_Vw_vmin_VwVw(VS(Q6_Vuw_vcl0_Vuw(m), SPW(2)), SPW(20)), Q6_V_vzero());
	ST(u, VA(SPW(13), VA(n2, n2)));
	V t0 = P[256], t1 = P[0];
#define PWR(o, a, b) { V r = Q6_Vw_vasl_VwVw(a, n2), i = Q6_Vw_vasl_VwVw(b, n2); P[o] = VA(vmul31(r, r), vmul31(i, i)); }
	for (int k = 0; k < 256; k++) PWR(k, R[k], I[k])
	PWR(256, t0, t1)
}
static void v_mel_s32(const s32 (*pw)[32], const s32 *u, const s32 *w, const u16 *band, int nmel, const s16 *lg, s16 *y, int ldy)
{
	for (int b = 0; b < nmel; b++) {
		s32 e[32] __attribute__((aligned(128))); int k0 = band[2 * b], n = band[2 * b + 1]; V a;
		for (int l = 0; l < 32; l++) e[l] = u[l] >= 24 ? 1 << (u[l] - 24) : 0;
		a = *(V *)e;
		for (int k = 0; k < n; k++, w++) a = VA(a, vmul31(((const V *)pw)[k0 + k], SPW(*w)));
		*(V *)e = a;
		for (int l = 0; l < 32; l++) {
			u32 v = e[l] > 0 ? e[l] : 1; int z = __builtin_clz(v); v <<= z;
			int i = v >> 23 & 255, f = v >> 15 & 255, o = (31 - z - u[l]) * 1024 + lg[i] + ((lg[256 + i] * f + 128) >> 8);
			y[l * ldy + b] = o > 32767 ? 32767 : o < -32768 ? -32768 : o;
		}
	}
}
