/* SPDX-License-Identifier: GPL-3.0-or-later */
/* llm_hvx.h: the operations of llm/ops.h for HVX v65, bit for bit the numbers of llm/ops.c.  After ops_hvx.h. */
#pragma once
#define WORDS(w) Q6_W_vshuff_VVR(HI(w), LO(w), -4)	/* products of halfwords come as even | odd: back in order */
#define RMPY Q6_Vw_vrmpyacc_VwVubRb
#define UH(m) ((m) * 0x10001u)

/* one row (plain, not interleaved): two groups at a time, so that both multipliers have an accumulator of their own */
static void q4_row1(const s8 *a, const s32 *gs, int K, const u8 *p, s32 *out)
{
	const V *sc = (const V *)(p + 128), *w = (const V *)(p + 128 + K), low = SPW(0x0f0f0f0f); const s32 *x = (const s32 *)a; V S = Q6_V_vzero();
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
	*(V *)out = Q6_Vw_vmpye_VwVuh(S, *(const V *)p);
}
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
/* the matrix w (N outputs in panels of 32) times rows of K inputs.  More than 2048 inputs go in parts, so that a part of eight rows stays in the
 * first-level cache.  Weights are fetched one part ahead of the one in work. */
enum { PART = 2048, RB = 4 };				/* at most 32 rows */
/* what the kernel reads again for every panel lies in the DSP's own memory (VTCM): in the cache the passing weights pushed out 7 % of it a panel */
typedef struct { V corr[RB][PART / 64 * 8 + 8], even[RB][PART / 64 + 2], splat[8], room[2][PART / 64 + 2 + 8]; } own_t;
static own_t own_ram __attribute__((aligned(128))), *own = &own_ram;
#define corr own->corr
#define even own->even
#define splat own->splat
static volatile u32 sum_calls;				/* new inputs: count of group_sums() */
static u32 variant;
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
static volatile u32 lonely;				/* the other did not come within two seconds: give up waiting */
extern u64 HAP_perf_get_time_us(void);
static s32 came_n(int u) { return came[u].n; }
static volatile s32 *trace[2];			/* where each unit was last, written through to memory: it survives a crash of the DSP */
extern int qurt_mem_cache_clean(u32 addr, u32 size, int op, int type);
static void mark(int u, int where, s32 a, s32 b) { volatile s32 *t = trace[u]; if (!t) return; t[0]++; t[1] = where; t[2] = a; t[3] = b; t[4] = came_n(u); qurt_mem_cache_clean((u32)t, 32, 0, 1); }
static void __attribute__((noinline)) meet(int u)	/* never inlined: no read may move across it */
{
	mark(u, 0, (s32)__builtin_return_address(0), 0);
	u32 me = came[u].n + 1, spin = 0; u64 t = 0;
	asm volatile("barrier" : : : "memory"); came[u].n = me;
	while ((s32)(came[!u].n - me) < 0) { asm volatile("pause(#8)"); if (++spin == 100000) { u64 z = HAP_perf_get_time_us(); spin = 0; if (!t) t = z; if (z - t > 2000000 || lonely) { lonely = 1; return; } } }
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
/* two units: more than eight rows are shared by rows, so both read the same panel at the same time and it comes from memory once;
 * up to eight rows are shared by panels, taken in pairs.  Unit 0 fetches for both. */
static void v_panels_q4(const s8 *p8, const s32 *gs, int rows, int K, const u8 *w, int N, s32 *out, int stride, int u, int k)
{
	const int B = 128 * (1 + K / 128 + K / 8), part = K <= PART ? K : 1920, alone = rows % 8 == 1, R = rows - alone, byrow = k > 1 && R > 8, step = k > 1 && !byrow ? 2 : 1;
	V *scale = own->room[u], *S = own->room[u] + PART / 64 + 2;	/* not on the stack: the second caller's is small */
	if (alone) {
		for (int c = 32 * u; c < N; c += 32 * k) { const u8 *p = w + c / 32 * B; ahead(p + k * B, B, p); q4_row1(p8 + R * K, gs + R * K / 32, K, p, out + R * stride + c); }
		if (!R) return;
		if (k > 1) meet(u);
	}
	for (int j = 0; j < K; j += part) {
		if (j && k > 1 && !byrow) meet(u);		/* the other may still be reading the first values of the part before */
		spread(gs, R, K / 32, j / 32, part / 32, u, k);
		for (int c = 0; c < N; c += 32 * step) {
			const u8 *q = w + c / 32 * B + 128 + K + j * 16;
			const int pieces = variant & 4 ? 4 : 1;	/* the next panel is fetched whole, or in quarters while this one is in work */
			if (!u && !(variant & 8) && pieces == 1) for (int i = 0; i < step; i++) {
				const int a = variant & 1 ? 2 : 1;	/* panels ahead */
				if (a == 2 && !c) ahead(q + (step + i) * B, part * 16, q);
				ahead(c + 32 * a * step < N || part == K ? q + (a * step + i) * B : w + i * B + 128 + K + (j + part) * 16, part * 16, w);
			}
			if (k > 1) meet(u);
			if (step == 2) { q += u * B; if (c + 32 * u >= N) break; }
			const u8 *p = q - j * 16 - K - 128; const V *sc = (const V *)(p + 128 + j), M = *(const V *)p; const int cc = c + (step == 2 ? 32 * u : 0);
			for (int i = 0; i < part / 128; i++) { W h = Q6_Wh_vunpack_Vb(sc[i]); scale[2 * i] = LO(h); scale[2 * i + 1] = HI(h); }
			for (int b = byrow ? u : 0; b * 8 < R; b += byrow ? k : 1) {
				const int n = R - b * 8 < 8 ? R - b * 8 : 8; s32 *o = out + b * 8 * stride + cc;
				for (int r = 0; r < 8; r++) S[r] = j && r < n ? *(V *)(o + r * stride) : Q6_V_vzero();
				if (pieces == 1) q4_kern8(p8 + b * 8 * K + 8 * j, q, corr[b], even[b], scale, splat, S, part / 64);
				else for (int i = 0; i < 4; i++) { const int h = part / 256; ahead(q + step * B + i * h * 1024, h * 1024, q); q4_kern8(p8 + b * 8 * K + 8 * j + i * h * 512, q + i * h * 1024, corr[b] + i * h * 8, even[b] + i * h, scale + i * h, splat, S, h); }
				for (int r = 0; r < n; r++) *(V *)(o + r * stride) = j + part < K ? S[r] : Q6_Vw_vmpye_VwVuh(S[r], M);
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
static void l_swish_s16(const s16 *x, int n, int shl, const s16 *sig, s16 *y)
{
	static lut_t t; static const s16 *have;
	if (have != sig) { lut_load(&t, sig); have = sig; }
	for (int i = 0; i < n; i += 128) {
		V a = LD(x + i), b = LD(x + i + 64), p = a, q = b; W s;
		for (int k = 0; k < shl; k++) p = Q6_Vh_vadd_VhVh_sat(p, p), q = Q6_Vh_vadd_VhVh_sat(q, q);
		s = lut_s16(&t, p, q); ST(y + i, MULR(a, LO(s))); if (n - i > 64) ST(y + i + 64, MULR(b, HI(s)));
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
	static lut_t t; static const s16 *have; V mx = LD(s), sum = Q6_V_vzero(), low = SPH(255);
	if (have != tab) { static s16 v[512]; for (int i = 0; i < 256; i++) v[i] = tab[i], v[i + 256] = tab[i] - tab[i + 1]; lut_load(&t, v); have = tab; }
	for (int i = 32; i < n; i += 32) mx = Q6_Vw_vmax_VwVw(mx, LD(s + i));
	mx = SPW(maxw(mx));
	for (int i = 0; i < n; i += 128) {
#define D(o) Q6_Vuw_vlsr_VuwR(Q6_Vw_vsub_VwVw(mx, LD(s + i + o)), sh)
#define Z(o) ({ W z = Q6_Wuw_vmpy_VuhRuh(Q6_Vh_vdeal_Vh(Q6_Vuh_vsat_VuwVuw(D(o + 32), D(o))), UH(m)); Q6_Vuh_vsat_VuwVuw(Q6_Vuw_vlsr_VuwR(HI(z), 15), Q6_Vuw_vlsr_VuwR(LO(z), 15)); })
		V a = Z(0), b = n - i > 64 ? Z(64) : a, x = Q6_Vb_vshuffo_VbVb(b, a); W v = lut16(x, t.v), d = lut16(x, t.v + 4), e;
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
