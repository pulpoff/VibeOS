/* SPDX-License-Identifier: GPL-3.0-or-later */
/* llm_hvx.h: the operations of llm/ops.h for HVX v65, bit for bit the numbers of llm/ops.c.  After ops_hvx.h. */
#pragma once
#define WORDS(w) Q6_W_vshuff_VVR(HI(w), LO(w), -4)	/* products of halfwords come as even | odd: back in order */
#define RMPY Q6_Vw_vrmpyacc_VwVubRb
#define UH(m) ((m) * 0x10001u)

/* one row (plain, not interleaved): two groups at a time, so that both multipliers have an accumulator of their own; S runs on */
static inline V q4_sum1(const s8 *a, const s32 *gs, int K, const u8 *scales, const u8 *weights, V S)
{
	const V *sc = (const V *)scales, *w = (const V *)weights, low = SPW(0x0f0f0f0f); const s32 *x = (const s32 *)a;
	for (int g = 0; g < K / 32; g += 4) {
		W s = Q6_Wh_vunpack_Vb(*sc++);
		for (int h = 0; h < 2; h++, gs += 2, x += 16, w += 8) {
			V t = SPW(-8 * gs[0]), u = SPW(-8 * gs[1]), sh = h ? HI(s) : LO(s);
#define STEP(v) { V p = w[v], q = w[v + 4]; t = RMPY(t, Q6_V_vand_VV(p, low), x[2 * v]); u = RMPY(u, Q6_V_vand_VV(q, low), x[2 * v + 8]); \
			t = RMPY(t, Q6_Vub_vlsr_VubR(p, 4), x[2 * v + 1]); u = RMPY(u, Q6_Vub_vlsr_VubR(q, 4), x[2 * v + 9]); }
			STEP(0) STEP(1) STEP(2) STEP(3)
#undef STEP
			S = Q6_Vw_vdmpyacc_VwVhVh_sat(S, Q6_Vh_vshuffe_VhVh(u, t), sh);
		}
	}
	return S;
}
static void q4_row1(const s8 *a, const s32 *gs, int K, const u8 *p, s32 *out) { *(V *)out = Q6_Vw_vmpye_VwVuh(q4_sum1(a, gs, K, p + 128, p + 128 + K, Q6_V_vzero()), *(const V *)p); }
/* up to eight packed rows */
static void q4_row8(const s8 *a, const s32 *gs, int rows, int K, const u8 *p, s32 *out, int stride)
{
	const int G = K / 32; const V *sc = (const V *)(p + 128), *w = (const V *)(p + 128 + K), low = SPW(0x0f0f0f0f); const s32 *x = (const s32 *)a; V S[8], T[8];
	static const s32 none[256];
	const s32 *q[8];
	for (int r = 0; r < 8; r++) S[r] = Q6_V_vzero(), q[r] = r < rows ? gs + r * G : none;
	for (int g = 0; g < G; g++, x += 64, w += 4) {
		V t0 = SPW(-8 * q[0][g]), t1 = SPW(-8 * q[1][g]), t2 = SPW(-8 * q[2][g]), t3 = SPW(-8 * q[3][g]), t4 = SPW(-8 * q[4][g]), t5 = SPW(-8 * q[5][g]), t6 = SPW(-8 * q[6][g]), t7 = SPW(-8 * q[7][g]);
#define HALF(u, o) t0 = RMPY(t0, u, x[o]); t1 = RMPY(t1, u, x[o + 1]); t2 = RMPY(t2, u, x[o + 2]); t3 = RMPY(t3, u, x[o + 3]); t4 = RMPY(t4, u, x[o + 4]); t5 = RMPY(t5, u, x[o + 5]); t6 = RMPY(t6, u, x[o + 6]); t7 = RMPY(t7, u, x[o + 7]);
#define STEP(v) { V b = w[v], l = Q6_V_vand_VV(b, low), h = Q6_Vub_vlsr_VubR(b, 4); HALF(l, 16 * v) HALF(h, 16 * v + 8) }
		STEP(0) STEP(1) STEP(2) STEP(3)
#undef STEP
#undef HALF
		if (!(g & 1)) { T[0] = t0; T[1] = t1; T[2] = t2; T[3] = t3; T[4] = t4; T[5] = t5; T[6] = t6; T[7] = t7; continue; }
		W s = Q6_Wh_vunpack_Vb(sc[g / 4]); V m = g & 2 ? HI(s) : LO(s);
#define ADD(r) S[r] = Q6_Vw_vdmpyacc_VwVhVh_sat(S[r], Q6_Vh_vshuffe_VhVh(t##r, T[r]), m);
		ADD(0) ADD(1) ADD(2) ADD(3) ADD(4) ADD(5) ADD(6) ADD(7)
#undef ADD
	}
	for (int r = 0; r < rows; r++) *(V *)(out + r * stride) = Q6_Vw_vmpye_VwVuh(S[r], *(const V *)p);
}
#include "q4_kern8.h"
#include "q4_kernn.h"
/* the matrix w (N outputs in panels of 32) times rows of K inputs.  More than 2048 inputs go in parts, so that a part of eight rows stays in the
 * first-level cache.  Weights are fetched one part ahead of the one in work. */
enum { PART = 2048, RB = 2 };				/* sixteen rows at a time */
/* what the kernel reads again for every panel lies in the DSP's own memory (VTCM): in the cache the passing weights pushed out 7 % of it a panel */
typedef struct { V corr[RB][PART / 64 * 8 + 8], even[RB][PART / 64 + 2], splat[8], room[2][PART / 64 + 2 + 8], acc[RB * 2048 / 32 * 8]; } own_t;
enum { MODE0 = 16 };
static own_t own_ram __attribute__((aligned(128))), *own = &own_ram;
#define corr own->corr
#define even own->even
#define splat own->splat
static volatile u32 sum_calls;				/* new inputs: count of group_sums() */
/* fetch ahead, but never past the end of a buffer: an address nobody owns brings the whole program down */
static const u8 *ends[16]; static int nends;
static inline void ahead(const void *q, u32 n, const void *from)
{
	const u8 *p = q; const u8 *end = 0;
	for (int i = 0; i < nends; i++) if (ends[i] > (const u8 *)from && (!end || ends[i] < end)) end = ends[i];
	if (end) { if (p >= end) return; if (p + n > end) n = end - p; }
	l2f(p, n);
}
/* the two vector units meet here: each counts its arrivals and waits for the other's count.  No lock, no memory but two words */
static struct { volatile u32 n; u32 pad[31]; } came[2] __attribute__((aligned(128)));
static volatile u32 lonely;				/* the other did not come within five seconds: give up waiting */
extern u64 HAP_perf_get_time_us(void);
extern int qurt_mem_cache_clean(u32 addr, u32 size, int op, int type);
static void __attribute__((noinline)) meet(int u)	/* never inlined: no read may move across it */
{
	u32 me = came[u].n + 1, spin = 0; u64 t = 0;
	asm volatile("barrier" : : : "memory"); came[u].n = me;
	while ((s32)(came[!u].n - me) < 0) { asm volatile("pause(#8)"); if (++spin == 100000) { u64 z = HAP_perf_get_time_us(); spin = 0; if (!t) t = z; if (z - t > 5000000 || lonely) { lonely = 1; return; } } }
	asm volatile("barrier" : : : "memory");
}
static void spread(const s32 *gs, int rows, int G, int g0, int n, int u, int k)	/* first values of the group sums: -8 x the group's inputs, 32 times */
{
	static u32 have[2]; static const s32 *of[2]; static int at[2], how[2];
	const int one = rows <= 8;
	if (have[u] == sum_calls && of[u] == gs && at[u] == g0 && how[u] == k) return;
	have[u] = sum_calls; of[u] = gs; at[u] = g0; how[u] = k;
	if (!u) for (int j = 0; j < 8; j++) for (int i = 0; i < 128; i++) ((u8 *)(splat + j))[i] = (i ^ j * 4) & 0x7c;
	for (int b = one ? 0 : u; b * 8 < rows; b += one ? 1 : k) for (int g = one ? n / 2 * u / k : 0; g < (one ? n / 2 * (u + 1) / k : n / 2); g++) for (int r = 0; r < 8; r++) {
		const s32 *v = gs + (b * 8 + r) * G + g0 + 2 * g; const int in = b * 8 + r < rows;
		((s32 *)(even[b] + g))[r] = in ? -8 * v[0] : 0; corr[b][g * 8 + r] = in ? SPW(-8 * v[1]) : Q6_V_vzero();
	}
	if (one && k > 1) meet(u);
}
/* A matrix lies in panels of 32 outputs: 128 bytes of factors, the scales, the weights.  More than 2048 inputs are read in several sweeps, so that
 * eight rows of a sweep's inputs stay in the first-level cache.  The model's own wide matrices (7680 inputs) lie in the file in just this order:
 * the factors of all 64 panels, then sweep by sweep scales and weights; in panels they lay 128 KB apart, on the same few places of the cache. */
enum { SWEEP = 1920, WIDE = 4 * SWEEP, HEADS = 64 * 128 };
static inline const u8 *swept(const u8 *w, int c, int j) { return w + HEADS + (j / SWEEP * 64 + c) * 17 * SWEEP; }
/* asks for panel c of the sweep that begins at input j; past the last panel comes the next sweep, past the last sweep the next matrix */
static inline void soon_panel(const u8 *w, int c, int P, int j, int part, int K, int B)
{
	if (K == WIDE) { ahead(swept(w, c, j), 17 * SWEEP, w); return; }
	if (part == K) { ahead(w + c * B, B, w); return; }
	if (c >= P) { c -= P; j += part; if (j >= K) return; }
	ahead(j ? w + c * B + 128 + j : w + c * B, j ? part : part + 128, w); ahead(w + c * B + 128 + K + j * 16, part * 16, w);
}
/* two units: up to eight rows are shared by panels, each unit runs through its own and they meet after every sweep; more rows are shared by
 * rows, both read the same panel at the same time and it comes from memory once */
static void v_panels_q4(const s8 *p8, const s32 *gs, int rows, int K, const u8 *w, int N, s32 *out, int stride, int u, int k)
{
	for (; rows > 8 * RB + 1; rows -= 8 * RB, p8 += 8 * RB * K, gs += 8 * RB * K / 32, out += 8 * RB * stride) { v_panels_q4(p8, gs, 8 * RB, K, w, N, out, stride, u, k); if (k > 1) meet(u); }
	const int B = 128 * (1 + K / 128 + K / 8), P = N / 32, wide = K == WIDE, part = K <= PART ? K : wide ? SWEEP : PART, alone = rows % 8 == 1, R = rows - alone;
	const int byrow = k > 1 && R > 8, step = byrow ? 1 : k, mine = byrow ? 0 : u;
	/* unfinished sums stay in the DSP's own memory, or the weights would push them out of the cache; there too, not on the stack: the second caller's is small */
	const int stay = part < K && P <= 64;
	V *scale = own->room[u], *S = own->room[u] + PART / 64 + 2;
	if (alone) {
		const s8 *a = p8 + R * K; const s32 *g = gs + R * K / 32; s32 *o = out + R * stride;
		if (!wide) for (int c = u; c < P; c += k) { const u8 *p = w + c * B; ahead(p + k * B, B, p); q4_row1(a, g, K, p, o + c * 32); }
		else for (int j = 0; j < K; j += part) for (int c = u; c < P; c += k) {
			const u8 *q = swept(w, c, j); V *s = own->acc + c;
			ahead(q + k * 17 * SWEEP, 17 * SWEEP, w);
			*s = q4_sum1(a + j, g + j / 32, part, q, q + SWEEP, j ? *s : Q6_V_vzero());
			if (j + part == K) *(V *)(o + c * 32) = Q6_Vw_vmpye_VwVuh(*s, ((const V *)w)[c]);
		}
		if (!R) return;
		if (k > 1) meet(u);
	}
	for (int j = 0; j < K; j += part) {
		if (j && k > 1 && !byrow) meet(u);		/* the other may still be reading the first values of the part before */
		spread(gs, R, K / 32, j / 32, part / 32, u, k);
		if (wide && !u && j + part == K) ahead(w, HEADS, w);
		for (int c = mine; c < P; c += step) {
			if (!byrow || !u) soon_panel(w, c + step, P, j, part, K, B);
			if (byrow) meet(u);
			const u8 *p = w + c * B, *q = wide ? swept(w, c, j) + SWEEP : p + 128 + K + j * 16; const V *sc = (const V *)(wide ? q - SWEEP : p + 128 + j);
			for (int i = 0; i < part / 128; i++) { W h = Q6_Wh_vunpack_Vb(sc[i]); scale[2 * i] = LO(h); scale[2 * i + 1] = HI(h); }
			for (int b = byrow ? u : 0; b * 8 < R; b += byrow ? k : 1) {
				const int n = R - b * 8 < 8 ? R - b * 8 : 8; s32 *o = out + b * 8 * stride + c * 32;
				if (stay) S = own->acc + (b * 64 + c) * 8;
				if (!stay || !j) for (int r = 0; r < 8; r++) S[r] = j && r < n ? *(V *)(o + r * stride) : Q6_V_vzero();
				(n <= 4 ? q4_kern4 : n <= 6 ? q4_kern6 : q4_kern8)(p8 + b * 8 * K + 8 * j, q, corr[b], even[b], scale, splat, S, part / 64);
				if (j + part == K) { const V M = wide ? ((const V *)w)[c] : *(const V *)p; for (int r = 0; r < n; r++) *(V *)(o + r * stride) = Q6_Vw_vmpye_VwVuh(S[r], M); }
				else if (!stay) for (int r = 0; r < n; r++) *(V *)(o + r * stride) = S[r];
			}
		}
	}
}
static void v_panel_q4(const s8 *p8, const s32 *gs, int rows, int K, const u8 *p, s32 *out, int stride) { v_panels_q4(p8, gs, rows, K, p, 32, out, stride, 0, 1); }
static void v_scale32(const s32 *x, s16 *y, int l, u32 m)
{
	V a = LD(x); a = l >= 0 ? Q6_Vw_vasl_VwR(a, l) : Q6_Vw_vasr_VwR(a, -l); a = Q6_Vw_vmpye_VwVuh(a, SPW(m));
	stn(y, Q6_Vh_vdeal_Vh(Q6_Vh_vasr_VwVwR_rnd_sat(a, a, 14)), 64);
}
static int v_any_above(const s32 *x, s32 t) { return maxw(LD(x)) > t; }
static void l_pack8(const s8 *a, int lda, int m, int k, s8 *o)
{
	const int alone = m % 8 == 1, n = m - alone;
	v_pack8(a, lda, n, k, o);
	if (alone) for (int j = 0; j < k; j += 128) ST(o + n * k + j, LD(a + n * lda + j));
}
static lut_t sig_t, exp_t; static const s16 *sig_of, *exp_of; static u8 spread_ix[2][128] __attribute__((aligned(128)));
static void sig_load(const s16 *sig) { lut_load(&sig_t, sig); sig_of = sig; }
static void exp_load(const s16 *tab) { static s16 v[512] __attribute__((aligned(128))); for (int i = 0; i < 256; i++) v[i] = tab[i], v[i + 256] = tab[i] - tab[i + 1]; lut_load(&exp_t, v); exp_of = tab; }
static void ix_load(void)
{
	for (int i = 0; i < 64; i++) spread_ix[0][2 * i] = i / 16, spread_ix[0][2 * i + 1] = 4 + i / 16, spread_ix[1][2 * i] = 8 + i / 16, spread_ix[1][2 * i + 1] = 12 + i / 16;
}
static void tables(const s16 *sig, const s16 *tab) { sig_load(sig); exp_load(tab); ix_load(); }	/* unit 0, before the units first meet: later nobody writes them */
static void l_swish_s16(const s16 *x, int n, int shl, const s16 *sig, s16 *y)
{
	if (sig_of != sig) sig_load(sig);
	for (int i = 0; i < n; i += 128) {
		V a = LD(x + i), b = LD(x + i + 64), p = a, q = b; W s;
		for (int k = 0; k < shl; k++) p = Q6_Vh_vadd_VhVh_sat(p, p), q = Q6_Vh_vadd_VhVh_sat(q, q);
		s = lut_s16(&sig_t, p, q); ST(y + i, MULR(a, LO(s))); if (n - i > 64) ST(y + i + 64, MULR(b, HI(s)));
	}
}
static void v_group_sums(const s8 *a, int K, s32 *g)	/* four vectors = 128 inputs give four sums */
{
	sum_calls++;
	for (int i = 0; i < K; i += 128, g += 4) {
		V s = Q6_Vw_vdmpy_VhRb(Q6_Vh_vdmpy_VubRb(Q6_V_vxor_VV(LD(a + i), SPW(0x80808080)), 0x01010101), 0x01010101);
		s = Q6_Vw_vadd_VwVw(s, Q6_V_vror_VR(s, 4)); s = Q6_Vw_vadd_VwVw(s, Q6_V_vror_VR(s, 8)); s = Q6_Vw_vadd_VwVw(s, Q6_V_vror_VR(s, 16));
		for (int j = 0; j < 4; j++) g[j] = Q6_R_vextract_VR(s, 32 * j) - 4096;
	}
}
static void v_row_q4(const s8 *a, const u8 *w, int G, s32 *out)
{
	const V low = SPW(0x0f0f0f0f);
	for (int g = 0; g < G; g += 8, a += 256, w += 128, out += 8) {
		W x = Q6_W_vdeal_VVR(LD(a + 128), LD(a), -4); V b = LD(w), s;
		s = Q6_Vw_vrmpyacc_VwVubVb(Q6_Vw_vrmpy_VubVb(Q6_V_vand_VV(b, low), LO(x)), Q6_Vub_vlsr_VubR(b, 4), HI(x));
		s = Q6_Vw_vadd_VwVw(s, Q6_V_vror_VR(s, 4)); s = Q6_Vw_vadd_VwVw(s, Q6_V_vror_VR(s, 8));
		for (int j = 0; j < 8; j++) out[j] = Q6_R_vextract_VR(s, 16 * j);
	}
}
static u32 v_maxabs_s32(const s32 *x, int n)
{
	V m = Q6_V_vzero();
	for (int i = 0; i < n; i += 32) m = Q6_Vw_vmax_VwVw(m, Q6_Vw_vabs_Vw_sat(LD(x + i)));
	return maxw(m);
}
static void v_scale_s32_s16(const s32 *x, s16 *y, int n, int l, u32 m)
{
	const V f = SPW(m);
	for (int i = 0; i < n; i += 64) {
		V a = LD(x + i), b = LD(x + i + 32);
		if (l >= 0) a = Q6_Vw_vasl_VwR(a, l), b = Q6_Vw_vasl_VwR(b, l); else a = Q6_Vw_vasr_VwR(a, -l), b = Q6_Vw_vasr_VwR(b, -l);
		ST(y + i, Q6_Vh_vdeal_Vh(Q6_Vh_vasr_VwVwR_rnd_sat(Q6_Vw_vmpye_VwVuh(b, f), Q6_Vw_vmpye_VwVuh(a, f), 14)));
	}
}
static u32 v_sumsq_s16(const s16 *x, int n)
{
	V s = Q6_V_vzero();
	for (int i = 0; i < n; i += 64) { V a = LD(x + i); W p = Q6_Ww_vmpy_VhVh(a, a); s = Q6_Vw_vadd_VwVw(s, Q6_Vw_vadd_VwVw(Q6_Vuw_vlsr_VuwR(LO(p), 10), Q6_Vuw_vlsr_VuwR(HI(p), 10))); }
	return sumw(s);
}
static void v_mulq15_s16(const s16 *x, const s16 *y, s16 *z, int n) { for (int i = 0; i < n; i += 64) ST(z + i, MULR(LD(x + i), LD(y + i))); }
static void v_mulr12_s16(const s16 *x, const s16 *y, s16 *z, int n)
{
	for (int i = 0; i < n; i += 64) { W p = Q6_Ww_vmpy_VhVh(LD(x + i), LD(y + i)); ST(z + i, Q6_Vh_vasr_VwVwR_rnd_sat(HI(p), LO(p), 12)); }
}
static void v_mulw_s16(const s16 *x, const s16 *y, s32 *z, int n)
{
	for (int i = 0; i < n; i += 64) { W p = Q6_Ww_vmpy_VhVh(LD(x + i), LD(y + i)); p = WORDS(p); ST(z + i, LO(p)); ST(z + i + 32, HI(p)); }
}
static void v_accum_s32(s32 *X, const s16 *y, int n, int m, int s)
{
	const V r = SPW(1 << (s - 1));
	for (int i = 0; i < n; i += 64) {
		W p = Q6_Ww_vmpy_VhRh(LD(y + i), UH(m)); p = WORDS(p);
		ST(X + i, Q6_Vw_vadd_VwVw(LD(X + i), Q6_Vw_vasr_VwR(Q6_Vw_vadd_VwVw(LO(p), r), s))); ST(X + i + 32, Q6_Vw_vadd_VwVw(LD(X + i + 32), Q6_Vw_vasr_VwR(Q6_Vw_vadd_VwVw(HI(p), r), s)));
	}
}
static void v_fir_s16(const s16 *const g[7], const s16 *w, const u16 m[7], s32 *out, int n)
{
	for (int i = 0; i < n; i += 64) {
		V a = Q6_V_vzero(), b = a; W p;
		for (int j = 0; j < 7; j++) { V f = SPW(m[j]); p = Q6_Ww_vmpy_VhVh(LD(g[j] + i), LD(w + j * n + i)); a = Q6_Vw_vadd_VwVw(a, Q6_Vw_vmpye_VwVuh(LO(p), f)); b = Q6_Vw_vadd_VwVw(b, Q6_Vw_vmpye_VwVuh(HI(p), f)); }
		p = Q6_W_vshuff_VVR(b, a, -4); ST(out + i, LO(p)); ST(out + i + 32, HI(p));
	}
}
static inline W cross(V a, V b, V c, V s, int neg) { W p = Q6_Ww_vmpy_VhVh(a, c), q = Q6_Ww_vmpy_VhVh(b, s); return neg ? Q6_Ww_vsub_WwWw(p, q) : Q6_Ww_vadd_WwWw(p, q); }
static void v_rope_s16(const s16 *x, const s16 *cs, s16 *y)
{
	V a = LD(x), b = LD(x + 64), c = LD(cs), s = LD(cs + 64); W p = cross(a, b, c, s, 1), q = cross(b, a, c, s, 0);
	ST(y, Q6_Vh_vasr_VwVwR_rnd_sat(HI(p), LO(p), 15)); ST(y + 64, Q6_Vh_vasr_VwVwR_rnd_sat(HI(q), LO(q), 15));
}
static void v_rope_row(const s16 *hi, const s16 *lo, s16 *cs) { v_rope_s16(hi, lo, cs); }	/* (c d - s t, s d + c t): the same product */

static void v_scores_block(const s8 *q, const s32 *qsum, int rows, const u8 *k, const u16 *scale, s32 *out)
{
	const V *b = (const V *)k, sc = LO(Q6_Wuw_vunpack_Vuh(LD(scale)));
	for (; rows > 0; rows -= 4, q += 512, qsum += 4, out += 128) {
		const s32 *x = (const s32 *)q; V s0 = Q6_V_vzero(), s1 = s0, s2 = s0, s3 = s0;
		for (int d = 0; d < 32; d++) { V v = b[d]; s0 = RMPY(s0, v, x[d]); s1 = RMPY(s1, v, x[d + 32]); s2 = RMPY(s2, v, x[d + 64]); s3 = RMPY(s3, v, x[d + 96]); }
#define OUT(r) if (rows > r) ST(out + 32 * r, Q6_Vw_vmpye_VwVuh(Q6_Vw_vasl_VwR(Q6_Vw_vsub_VwVw(s##r, SPW(128 * qsum[r])), 9), sc));
		OUT(0) OUT(1) OUT(2) OUT(3)
#undef OUT
	}
}
static u32 v_softmax_s16(const s32 *s, int n, int sh, u32 m, const s16 *tab, s16 *p)
{
	V mx = LD(s), sum = Q6_V_vzero(), low = SPH(255);
	if (exp_of != tab) exp_load(tab);
	for (int i = 32; i < n; i += 32) mx = Q6_Vw_vmax_VwVw(mx, LD(s + i));
	mx = SPW(maxw(mx));
	for (int i = 0; i < n; i += 128) {
#define D(o) Q6_Vuw_vlsr_VuwR(Q6_Vw_vsub_VwVw(mx, LD(s + i + o)), sh)
#define Z(o) ({ W z = Q6_Wuw_vmpy_VuhRuh(Q6_Vh_vdeal_Vh(Q6_Vuh_vsat_VuwVuw(D(o + 32), D(o))), UH(m)); Q6_Vuh_vsat_VuwVuw(Q6_Vuw_vlsr_VuwR(HI(z), 15), Q6_Vuw_vlsr_VuwR(LO(z), 15)); })
		V a = Z(0), b = n - i > 64 ? Z(64) : a, x = Q6_Vb_vshuffo_VbVb(b, a); W v = lut16(x, exp_t.v), d = lut16(x, exp_t.v + 4), e;
#define P(u, z) ({ e = Q6_Wuw_vmpy_VuhVuh(u(d), Q6_V_vand_VV(z, low)); Q6_Vh_vsub_VhVh(u(v), Q6_Vuh_vasr_VuwVuwR_sat(HI(e), LO(e), 8)); })
		a = P(LO, a); a = first(a, 2 * (n - i)); ST(p + i, a); sum = Q6_Vw_vdmpyacc_VwVhRb(sum, a, 0x01010101);
		if (n - i > 64) { b = P(HI, b); b = first(b, 2 * (n - i - 64)); ST(p + i + 64, b); sum = Q6_Vw_vdmpyacc_VwVhRb(sum, b, 0x01010101); }
#undef P
#undef Z
#undef D
	}
	return sumw(sum);
}
static u32 v_weigh_s16(const s16 *p, const u16 *vs, u16 *w, int n, u32 *mx)
{
	V s = Q6_V_vzero(), m = s, one = SPW(1);
	for (int i = 0; i < n; i += 64) {
		W q = Q6_Wuw_vmpy_VuhVuh(first(LD(p + i), 2 * (n - i)), LD(vs + i)); V a = Q6_Vuw_vlsr_VuwR(Q6_Vw_vadd_VwVw(Q6_Vuw_vlsr_VuwR(LO(q), 14), one), 1), b = Q6_Vuw_vlsr_VuwR(Q6_Vw_vadd_VwVw(Q6_Vuw_vlsr_VuwR(HI(q), 14), one), 1);
		s = Q6_Vw_vadd_VwVw(s, Q6_Vw_vadd_VwVw(a, b)); m = Q6_Vw_vmax_VwVw(m, Q6_Vw_vmax_VwVw(a, b)); ST(w + i, Q6_Vuh_vsat_VuwVuw(b, a));
	}
	*mx = maxw(m);
	return sumw(s);
}
static u32 v_split_u14(const u16 *w, int n, u32 m, int sh, s8 *hi, s8 *lo)
{
	V s = Q6_V_vzero(), one = SPW(1), top = SPW(16383), low = SPH(127);
	for (int i = 0; i < n; i += 128) {
		V v[2];
		for (int j = 0; j < 2; j++) {
			W q = Q6_Wuw_vmpy_VuhRuh(n - i > 64 * j ? first(LD(w + i + 64 * j), 2 * (n - i - 64 * j)) : Q6_V_vzero(), UH(m));
			V a = Q6_Vw_vmin_VwVw(Q6_Vuw_vlsr_VuwR(Q6_Vw_vadd_VwVw(Q6_Vuw_vlsr_VuwR(LO(q), sh - 1), one), 1), top), b = Q6_Vw_vmin_VwVw(Q6_Vuw_vlsr_VuwR(Q6_Vw_vadd_VwVw(Q6_Vuw_vlsr_VuwR(HI(q), sh - 1), one), 1), top);
			s = Q6_Vw_vadd_VwVw(s, Q6_Vw_vadd_VwVw(a, b)); v[j] = Q6_Vh_vshuffe_VhVh(b, a);
		}
		stn(hi + i, Q6_Vb_vpacke_VhVh(Q6_Vuh_vlsr_VuhR(v[1], 7), Q6_Vuh_vlsr_VuhR(v[0], 7)), n - i < 128 ? n - i : 128); stn(lo + i, Q6_Vb_vpacke_VhVh(Q6_V_vand_VV(v[1], low), Q6_V_vand_VV(v[0], low)), n - i < 128 ? n - i : 128);
	}
	return sumw(s);
}
static void v_values_block(const s8 *hi, const s8 *lo, u32 wsum, int n, const u8 *v, s32 *out)
{
	const V *b = (const V *)v; const s32 *x = (const s32 *)hi, *y = (const s32 *)lo; V h = Q6_V_vzero(), l = h;
	for (int t = 0; t < n / 4; t++) h = RMPY(h, b[t], x[t]), l = RMPY(l, b[t], y[t]);
	ST(out, Q6_Vw_vsub_VwVw(Q6_Vw_vadd_VwVw(Q6_Vw_vasl_VwR(h, 7), l), SPW(128 * wsum)));
}
static void v_weave(const s8 *hi, const s8 *lo, u32 step, int n, s8 *w)
{
	for (int t = 0; t < n; t += 128, w += 1024) {	/* eight vectors, riffled three times */
		V a[8], b[8];
		for (int q = 0; q < 4; q++) a[q] = LD(hi + q * step + t), a[q + 4] = LD(lo + q * step + t);
#define RIFFLE(x, y) for (int i = 0; i < 4; i++) { W r = Q6_W_vshuff_VVR(x[i + 4], x[i], -4); y[2 * i] = LO(r); y[2 * i + 1] = HI(r); }
		RIFFLE(a, b) RIFFLE(b, a) RIFFLE(a, b)
#undef RIFFLE
		for (int i = 0; i < 8; i++) ST(w + 128 * i, b[i]);
	}
}
/* every vector of values is loaded once for four queries */
static void v_values_four(const s8 *w, int n, const u8 *v, s32 *const out[4])
{
	const V *b = (const V *)v; V h0 = Q6_V_vzero(), h1 = h0, h2 = h0, h3 = h0, l0 = h0, l1 = h0, l2 = h0, l3 = h0; const u64 *x = (const u64 *)w;
	for (int t = 0; t < n / 4; t++, x += 4) {
		const V k = b[t]; const u64 p = x[0], q = x[1], r = x[2], s = x[3];
		h0 = RMPY(h0, k, (s32)p); h1 = RMPY(h1, k, (s32)(p >> 32)); h2 = RMPY(h2, k, (s32)q); h3 = RMPY(h3, k, (s32)(q >> 32));
		l0 = RMPY(l0, k, (s32)r); l1 = RMPY(l1, k, (s32)(r >> 32)); l2 = RMPY(l2, k, (s32)s); l3 = RMPY(l3, k, (s32)(s >> 32));
	}
#define OUT(q) ST(out[q], Q6_Vw_vadd_VwVw(LD(out[q]), Q6_Vw_vadd_VwVw(Q6_Vw_vasl_VwR(h##q, 7), l##q)));
	OUT(0) OUT(1) OUT(2) OUT(3)
#undef OUT
}

/* 128 tokens at a time: each byte holds two groups of four signs, each group is one look into a table of its 16 sums */
static void v_first_look(const s8 *a, const u8 *w, const u16 *f, int blocks, s32 *id)
{
	static V T[128]; static s16 v[128] __attribute__((aligned(128))); static s32 val[64]; const V low = SPW(0x0f0f0f0f);
	for (int g = 0; g < 512; g++, a += 4) {		/* four tables lie in one vector: quarters 0 and 1 in the even places, 2 and 3 in the odd ones */
		s16 *t = (s16 *)(T + g / 4) + (g & 1) * 32 + (g >> 1 & 1), h[16];
		h[0] = -a[0] - a[1] - a[2] - a[3]; for (int i = 0; i < 4; i++) for (int n = 0; n < 1 << i; n++) h[n | 1 << i] = h[n] + 2 * a[i];
		for (int n = 0; n < 16; n++) t[2 * n] = h[n] >> 1;
	}
	for (int i = 0; i < 64; i++) val[i] = -0x80000000, id[i] = 0;
	l2f(w, 32768);
	for (int b = 0; b < blocks; b++, w += 32768, f += 128) {
		W s = Q6_W_vcombine_VV(Q6_V_vzero(), Q6_V_vzero()); const V *p = (const V *)w;
		if (b + 1 < blocks) l2f(w + 32768, 32768);
		for (int k = 0; k < 128; k++, p += 2) {
			V x = p[0], y = p[1], t = T[k];
			s = Q6_Wh_vadd_WhWh_sat(s, Q6_Wh_vlut16_VbVhR_nomatch(Q6_V_vand_VV(x, low), t, 0)); s = Q6_Wh_vadd_WhWh_sat(s, Q6_Wh_vlut16_VbVhR_nomatch(Q6_Vub_vlsr_VubR(x, 4), t, 1));
			s = Q6_Wh_vadd_WhWh_sat(s, Q6_Wh_vlut16_VbVhR_nomatch(Q6_V_vand_VV(y, low), t, 2)); s = Q6_Wh_vadd_WhWh_sat(s, Q6_Wh_vlut16_VbVhR_nomatch(Q6_Vub_vlsr_VubR(y, 4), t, 3));
		}
		s = Q6_W_vshuff_VVR(HI(s), LO(s), -2);
		W q = Q6_Ww_vmpy_VhVuh(LO(s), LD(f)), r = Q6_Ww_vmpy_VhVuh(HI(s), LD(f + 64)); V e = Q6_Vh_vshuffo_VhVh(HI(q), LO(q)), o = Q6_Vh_vshuffo_VhVh(HI(r), LO(r));
		if (maxh(Q6_Vh_vmax_VhVh(e, o)) <= val[63]) continue;
		ST(v, e); ST(v + 64, o);
		for (int c = 0; c < 128; c++) { int k = 63, z = v[c]; if (z <= val[k]) continue; for (; k && val[k - 1] < z; k--) val[k] = val[k - 1], id[k] = id[k - 1]; val[k] = z; id[k] = b * 128 + c; }
	}
}

/* ---- the drafter's */
static void v_dconv_s16(const s16 *x0, const s16 *x1, const s16 *base, const s16 *kc, const int f[4], s32 *y, int n)
{
	const s32 f0 = UH(f[0]), f1 = UH(f[1]), f2 = UH(f[2]), f3 = UH(f[3]);
	if (!spread_ix[1][1]) ix_load();
	for (int g = 0; g < n / 256; g++) {	/* 16 coefficients, each for 16 channels: spread by table */
		V t0 = Q6_Vh_vshuff_Vh(LD(kc + g / 4 * 64)), t1 = Q6_Vh_vshuff_Vh(LD(kc + 128 + g / 4 * 64));
		for (int j = 0; j < 2; j++) {
			V i = *(V *)spread_ix[j]; W k0 = Q6_Wh_vlut16_VbVhR_nomatch(i, t0, g & 3), k1 = Q6_Wh_vlut16_VbVhR_nomatch(i, t1, g & 3);
			for (int h = 0; h < 2; h++) {
				const int c = g * 256 + j * 128 + h * 64; W p, r;
				p = Q6_Ww_vmpy_VhRh(LD(base + c), f0); r = Q6_Ww_vmpy_VhRh(h ? HI(k0) : LO(k0), f1); p = Q6_Ww_vadd_WwWw(p, r);
				V a = Q6_Vh_vasr_VwVwR_rnd_sat(HI(p), LO(p), 15); r = Q6_Ww_vmpy_VhVh(a, LD(x0 + c));
				if (x1) {
					W q = Q6_Ww_vmpy_VhRh(LD(base + n + c), f2), e = Q6_Ww_vmpy_VhRh(h ? HI(k1) : LO(k1), f3); q = Q6_Ww_vadd_WwWw(q, e);
					a = Q6_Vh_vasr_VwVwR_rnd_sat(HI(q), LO(q), 15); r = Q6_Ww_vadd_WwWw(r, Q6_Ww_vmpy_VhVh(a, LD(x1 + c)));
				}
				r = WORDS(r); ST(y + c, LO(r)); ST(y + c + 32, HI(r));
			}
		}
	}
}
static void v_shift_s32(s32 *x, int n, int s) { for (int i = 0; i < n; i += 32) ST(x + i, Q6_Vw_vasr_VwR(LD(x + i), s)); }
static s32 v_max_s32(const s32 *x, int n) { V m = LD(x); for (int i = 32; i < n; i += 32) m = Q6_Vw_vmax_VwVw(m, LD(x + i)); return maxw(m); }
static void v_follow16(const s8 *p, const s16 *h, const s8 *s, const s32 id[16], s32 out[16])
{
	V a[4];
	for (int i = 0; i < 2; i++) { W x = Q6_Wh_vunpack_Vb(LD(p + 128 * i)), l = Q6_Ww_vmpy_VhVh(LO(x), LD(h + 128 * i)), g = Q6_Ww_vmpy_VhVh(HI(x), LD(h + 128 * i + 64)); a[2 * i] = Q6_Vh_vasr_VwVwR_rnd_sat(HI(l), LO(l), 8); a[2 * i + 1] = Q6_Vh_vasr_VwVwR_rnd_sat(HI(g), LO(g), 8); }
	for (int c = 0; c < 16; c++) { const s8 *y = s + (size_t)id[c] * 256; W k = Q6_Wh_vunpack_Vb(LD(y)), l = Q6_Wh_vunpack_Vb(LD(y + 128)); V t = Q6_Vw_vdmpy_VhVh_sat(a[0], LO(k)); t = Q6_Vw_vdmpyacc_VwVhVh_sat(t, a[1], HI(k)); t = Q6_Vw_vdmpyacc_VwVhVh_sat(t, a[2], LO(l)); t = Q6_Vw_vdmpyacc_VwVhVh_sat(t, a[3], HI(l)); out[c] = sumw(t); }
}

/* ---- the eye's */
static void turn32(V *a, V *b)	/* 32 vectors of 32 words: rows become columns: riffled five times; the result is in b */
{
	for (int s = 0; s < 5; s++) { V *x = s & 1 ? b : a, *y = s & 1 ? a : b; for (int i = 0; i < 16; i++) { W r = Q6_W_vshuff_VVR(x[i + 16], x[i], -4); y[2 * i] = LO(r); y[2 * i + 1] = HI(r); } }
}
/* The picture's rows lie still in the DSP's own memory, 32 beside each other, the weights stream past: eight outputs at a time in the scalar registers.
 * A weight is read from memory once for up to 128 rows. */
static void v_product8(const s8 *a, int rows, int K, const u32 *M, const s32 *S, const s8 *w, int N, s32 *out, int stride, int again, int u, int k)
{
	enum { ROOM = 160 << 10 };
	u8 *in = (u8 *)own; V *t = (V *)(in + ROOM) + 128 * u, *v = t + 32;	/* these tables of the 4-bit kernel are made anew before each use */
	const int most = ROOM / K & ~31; const V flip = SPW(0x80808080);
	for (int r0 = 0; r0 < rows; r0 += most) {
		const int n = rows - r0 < most ? rows - r0 : most;
		if (!again || rows > most) {	/* else they lie there still */
			if (k > 1) meet(u);
			for (int b = u; b * 32 < n; b += k) for (int i = 0; i < K; i += 128) {
				for (int r = 0; r < 32; r++) t[r] = b * 32 + r < n ? Q6_V_vxor_VV(LD(a + (size_t)(r0 + b * 32 + r) * K + i), flip) : flip;
				turn32(t, v); for (int r = 0; r < 32; r++) ((V *)(in + b * 32 * K + i * 32))[r] = v[r];
			}
			if (k > 1) meet(u);
		}
		for (int c = 32 * u; c < N; c += 32 * k) {
			if (c + 32 * k < N) ahead(w + (size_t)(c + 32 * k) * K, 32 * K, w); else if (r0 + most < rows) ahead(w + (size_t)32 * u * K, 32 * K, w);
			for (int b = 0; b * 32 < n; b++) {
				for (int g = 0; g < 4; g++) kern8(w + (size_t)(c + 8 * g) * K, in + b * 32 * K, (s32 *)(t + 8 * g), K);
				for (int o = 0; o < 32; o++) t[o] = Q6_Vw_vmpye_VwVuh(Q6_Vw_vsub_VwVw(t[o], SPW(S[c + o])), SPW(M[c + o]));
				turn32(t, v);
				for (int r = 0; r < 32 && b * 32 + r < n; r++) ST(out + (size_t)(r0 + b * 32 + r) * stride + c, v[r]);
			}
		}
	}
	if (k > 1) meet(u);
}
static void v_conv9_s16(const s16 *const x[9], const s16 *k, s16 *y, int n)
{
	for (int i = 0; i < n; i += 64) { V s = Q6_V_vzero(); for (int j = 0; j < 9; j++) s = Q6_Vh_vadd_VhVh_sat(s, MULR(LD(k + j * n + i), LD(x[j] + i))); ST(y + i, s); }
}
static void v_scores64(const s8 *q, const s32 *qsum, int rows, const u8 *k, const u16 *scale, s32 *out)
{
	const V *b = (const V *)k, sc = LO(Q6_Wuw_vunpack_Vuh(LD(scale)));
	for (; rows > 0; rows -= 4, q += 256, qsum += 4, out += 128) {
		const s32 *x = (const s32 *)q; V s0 = Q6_V_vzero(), s1 = s0, s2 = s0, s3 = s0;
		for (int d = 0; d < 16; d++) { V v = b[d]; s0 = RMPY(s0, v, x[d]); s1 = RMPY(s1, v, x[d + 16]); s2 = RMPY(s2, v, x[d + 32]); s3 = RMPY(s3, v, x[d + 48]); }
#define OUT(r) ST(out + 32 * r, Q6_Vw_vmpye_VwVuh(Q6_Vw_vasl_VwR(Q6_Vw_vsub_VwVw(s##r, SPW(128 * qsum[r])), 9), sc));
		OUT(0) OUT(1) OUT(2) OUT(3)
#undef OUT
	}
}
