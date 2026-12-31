/* SPDX-License-Identifier: GPL-3.0-or-later */
/* draft.c: DFlash2 in integers, part of llm.c (it uses its operations and scratch).  Rows: the anchor and blanks, which see each other and the
 * context: keys and values made from the residual stream of five layers of the big model. */
#include "draft.h"

#ifdef DUMP
#include <stdio.h>
static FILE *dumpf; static void dumpx(const char *n, const int32_t *x, int rows, int stride, int w, const float *u, float f) { if (!dumpf) dumpf = fopen("draft.dump", "wb"); char nm[16] = { 0 }; for (int i = 0; n[i] && i < 15; i++) nm[i] = n[i]; int32_t h[2] = { rows, w }; fwrite(nm, 1, 16, dumpf); fwrite(h, 4, 2, dumpf); for (int r = 0; r < rows; r++) for (int i = 0; i < w; i++) { float v = (float)x[r * stride + i] * (u ? u[r] * f : f); fwrite(&v, 4, 1, dumpf); } fflush(dumpf); }
#else
#define dumpx(...)
#endif
#ifdef STAGES
static volatile uint64_t dstage_t[8]; static uint64_t dstage_0;
#define DSTAGE(k) if (!u) { uint64_t z_ = HAP_perf_get_pcycles(); dstage_t[k] += z_ - dstage_0; dstage_0 = z_; }
#define DSTART if (!u) dstage_0 = HAP_perf_get_pcycles();
#else
#define DSTAGE(k)
#define DSTART
#endif
struct draft {
	const struct draft_head *h;
	const uint8_t *f, *f2;		/* the file in two pieces, cut before the fourth layer */
	int slots, base, n, vocab, mask;	/* n context rows; the first has position base */
	uint8_t *K[DL], *V[DL];
	uint16_t *KS[DL], *VS[DL];
	int16_t *Nx, *Kc, *Ox;		/* [DB][H] normed rows, [DB][512] coefficients, [DB][H] outputs */
	int32_t *X, *T;			/* [DB][H], [DB][2 * 3072] */
	int8_t *A;			/* [ROWS][5 H] */
	float nu[DB], ku[DB], ou[DB], logit[DB][16], mass[DB], vmax[DL];
	int32_t cand[DB][16];
};
enum { P_ROPE, P_FC, P_HNORM, P_CTX, P_LAYER, Q_INORM = 0, Q_ACONV, Q_ABASE, Q_QKV, Q_QN, Q_KN, Q_O, Q_PNORM, Q_MCONV, Q_MBASE, Q_W13, Q_W2, P_NORM = P_LAYER + DL * 12, P_SELH, P_PRED, P_SUCC };
#define DPART(k) (d->h->at[k] < d->h->at[4 + 3 * 12] ? d->f + d->h->at[k] : d->f2 + (d->h->at[k] - d->h->at[4 + 3 * 12]))
#define DF(k) (d->h->f[k])

size_t draft_size(int slots)
{
	return AL(sizeof(struct draft)) + DL * (2 * (size_t)slots * NK * HD + 2 * AL((size_t)slots * NK * 2)) + 2 * AL(DB * H * 2) + AL(DB * 512 * 2) + AL(DB * H * 4) + AL((size_t)ROWS * DL * 1024 * 4 + DB * 6144 * 4) + AL(ROWS * 5 * H);
}
draft *draft_init(void *work, const void *file, const void *file2, int slots, int vocab, int mask)
{
	uint8_t *b = work;
	draft *d = work;
	b += AL(sizeof *d);
	d->h = file; d->f = file; d->f2 = file2 ? file2 : (const uint8_t *)file + d->h->at[4 + 3 * 12]; d->slots = slots; d->vocab = vocab; d->mask = mask;
	for (int l = 0; l < DL; l++) {
		size_t s = (size_t)slots * NK;
		d->K[l] = b; b += s * HD; d->V[l] = b; b += s * HD; d->KS[l] = (uint16_t *)b; b += AL(s * 2); d->VS[l] = (uint16_t *)b; b += AL(s * 2);
	
	}
	d->Nx = (int16_t *)b; b += AL(DB * H * 2); d->Ox = (int16_t *)b; b += AL(DB * H * 2); d->Kc = (int16_t *)b; b += AL(DB * 512 * 2);
	d->X = (int32_t *)b; b += AL(DB * H * 4); d->T = (int32_t *)b; b += AL((size_t)ROWS * DL * 1024 * 4 + DB * 6144 * 4); d->A = (int8_t *)b;
	d->base = d->n = 0;
	return d;
}
void draft_restart(draft *d, int pos) { d->base = pos; d->n = 0; }

static const float DV_UNIT = 64.0f / 127 / 65535;	/* values: the largest magnitude a scale can hold is 64 */
static void dcos(const draft *d, int pos, int16_t *cs) { const int16_t *r = (const int16_t *)DPART(P_ROPE); rope_row(r + pos / 64 * HD, r + (192 + pos % 64) * HD, cs); }
static void put_key(draft *d, struct scratch *z, int l, int h, int s, const int32_t *t, float u, const int16_t *cs)
{
	int8_t *q = (int8_t *)z->Z;
	uint8_t *k = d->K[l] + (size_t)h * d->slots * HD + s / 32 * 32 * HD + s % 32 * 4;
	const float unit = DF(P_LAYER + l * 12 + Q_KN) * (11.3137085f * 32768.0f / 127.0f / 65535.0f);
	float v = rmsnorm(t, u, (const int16_t *)DPART(P_LAYER + l * 12 + Q_KN), DF(P_LAYER + l * 12 + Q_KN), 1e-5f, z->Xv, z->Y, HD), x;
	for (int i = 0; i < HD; i++) z->Bv[i] = z->Y[i] >> 1;
	rope_s16(z->Bv, cs, z->Cv);
	v = quant(z->Cv, q, HD, 2 * v, 0);
	for (int i = 0; i < HD; i++) k[i / 4 * 128 + i % 4] = (uint8_t)(q[i] + 128);
	x = v * rcp(unit) + 0.5f; d->KS[l][h * d->slots + s] = x > 65535 ? 65535 : (uint16_t)x;
}
static void put_value(draft *d, struct scratch *z, int l, int h, int s, const int32_t *t, float u)
{
	int8_t *q = (int8_t *)z->Z;
	uint8_t *k = d->V[l] + (size_t)h * d->slots * HD + s / 4 * 128 + s % 4;
	float x = quant(z->Cv, q, HD, to16(t, z->Cv, HD, u), 0);
	for (int i = 0; i < HD; i++) k[(size_t)(i / 32) * d->slots * 32 + i % 32 * 4] = (uint8_t)(q[i] + 128);
	x = x * rcp(DV_UNIT) + 0.5f; d->VS[l][h * d->slots + s] = x > 65535 ? 65535 : (uint16_t)x;
}
static void dproduct(llm *m, const draft *d, int part, int N, int K, int rows, int32_t *out, int stride, int u)	/* rows lie in m->m->A */
{
	pack_rows(m, 0, rows, K, u);
	panels_q4(m->m->A8, m->m->G, rows, K, DPART(part), N, out, stride, u, m->k);
	SYNC(m, u);
}

static void pack_rows_wide(llm *m, int first, int rows, int u)
{
	struct mem *b = m->m;
	SYNC(m, u);
	for (int r = u; r < rows; r += m->k) group_sums(b->A + (size_t)(first + r) * 5 * H, 5 * H, b->G + (size_t)r * 5 * H / 32);
	if (!u) pack8(b->A + (size_t)first * 5 * H, 5 * H, rows, 5 * H, b->A8);
	SYNC(m, u);
}

void draft_context(draft *d, llm *m, const uint8_t *row, int n, int u)
{
	struct mem *b = m->m;
	struct scratch *z = b->u + u;
	const int wide = DL * 1024;
	int16_t cs[HD];
	SYNC_ALL(m, u);
	if (!u) {
		if (d->n + n + DB > d->slots)
			draft_restart(d, d->base + d->n);	/* full: begin afresh, the last words are what counts */
		m->k = m->units;
	}
	SYNC_ALL(m, u);
	if (!u) for (int r = 0; r < n; r++) dumpx("tap", m->tap + (size_t)(row ? row[r] : r) * 5 * H, 1, 0, 5 * H, 0, 1 / 1048576.0f);
	for (int r = u; r < n; r += m->k) {		/* five residuals side by side, one unit */
		const int s = row ? row[r] : r;
		float top = 1e-9f;
		for (int t = 0; t < 5; t++) { float v = (float)maxabs_s32(m->tap + ((size_t)s * 5 + t) * H, H) * rcp(m->tapc[t]); top = v > top ? v : top; }
		for (int t = 0; t < 5; t++) {
			scale_by(m->tap + ((size_t)s * 5 + t) * H, z->Y, H, 32500.0f * rcp(top * m->tapc[t]));
			quant_s16_s8(z->Y, H, 16384, 7, b->A + (size_t)r * 5 * H + t * H);
		}
		m->aunit[r] = top * (256.0f / 32500.0f / 1048576.0f);
	}
	for (int i = 0; i < n; i += 8) {	/* 10240 inputs: eight rows at a time fit the packing room */
		const int c = n - i < 8 ? n - i : 8;
		pack_rows_wide(m, i, c, u);
		panels_q4(b->A8, b->G, c, 5 * H, DPART(P_FC), H, d->T + (size_t)i * H, H, u, m->k);
		SYNC(m, u);
	}
	if (!u) dumpx("fc", d->T, n, H, H, m->aunit, DF(P_FC));
	for (int r = u; r < n; r += m->k) {
		float f = rmsnorm(d->T + (size_t)r * H, m->aunit[r] * DF(P_FC), (const int16_t *)DPART(P_HNORM), DF(P_HNORM), 1e-5f, z->Xv, z->Y, H);
		m->aunit[r] = quant(z->Y, b->A + r * H, H, f, 0);
	}
	dproduct(m, d, P_CTX, wide, H, n, d->T, wide, u);
	for (int r = u; r < n; r += m->k) {
		dcos(d, d->base + d->n + r, cs);
		for (int l = 0; l < DL; l++)
			for (int h = 0; h < NK; h++) {
				put_key(d, z, l, h, d->n + r, d->T + (size_t)r * wide + l * 1024 + h * HD, m->aunit[r] * DF(P_CTX), cs);
				put_value(d, z, l, h, d->n + r, d->T + (size_t)r * wide + l * 1024 + 512 + h * HD, m->aunit[r] * DF(P_CTX));
			}
	}
	SYNC(m, u);
	if (!u) d->n += n;
	SYNC_ALL(m, u);
}

/* y[r] = (base0 + k0) x[r] + (base1 + k1) x[r - 1], coefficients in groups of 16 channels; returns the unit of y */
static float dconv(const int16_t *x0, float u0, const int16_t *x1, float u1, const int16_t *base, float fb, const int16_t *kc, float fk, int32_t *y)
{
	const float r1 = x1 ? u1 * rcp(u0) : 0, uc = (r1 > 1 ? r1 : 1) * (32767.0f * (fb + fk)) * (1.0f / 16383.0f), s = 32768.0f * rcp(uc);
	const int b0 = (int)(fb * s + 0.5f), k0 = (int)(fk * s + 0.5f), b1 = (int)(fb * r1 * s + 0.5f), k1 = (int)(fk * r1 * s + 0.5f);
	dconv_s16(x0, x1, base, kc, (int[4]){ b0, k0, b1, k1 }, y, H);
	return u0 * uc;
}
static void side_in(draft *d, llm *m, int l, int norm, int B, int u)	/* X -> normed -> coefficients, and the convolved rows as inputs A */
{
	struct mem *b = m->m;
	struct scratch *z = b->u + u;
	const int p = P_LAYER + l * 12;
	for (int r = u; r < B; r += m->k) {
		d->nu[r] = rmsnorm(d->X + r * H, 1 / 65536.0f, (const int16_t *)DPART(p + norm), DF(p + norm), 1e-5f, z->Xv, d->Nx + r * H, H);
		m->aunit[r] = quant(d->Nx + r * H, b->A + r * H, H, d->nu[r], 0);
	}
	dproduct(m, d, p + norm + 1, 512, H, B, d->T, 6144, u);
	for (int r = u; r < B; r += m->k) d->ku[r] = to16(d->T + r * 6144, d->Kc + r * 512, 512, m->aunit[r] * DF(p + norm + 1));
	SYNC(m, u);
	for (int r = u; r < B; r += m->k) {
		float f = dconv(d->Nx + r * H, d->nu[r], r ? d->Nx + (r - 1) * H : NULL, r ? d->nu[r - 1] : 0, (const int16_t *)DPART(p + norm + 2), DF(p + norm + 2), d->Kc + r * 512, d->ku[r], z->Z);
		f = to16(z->Z, z->Y, H, f);
		m->aunit[r] = quant(z->Y, b->A + r * H, H, f, 0);
	}
}
static void side_out(draft *d, llm *m, int l, int norm, int B, float f, int u)	/* X += conv(T) */
{
	struct scratch *z = m->m->u + u;
	const int p = P_LAYER + l * 12;
	for (int r = u; r < B; r += m->k) d->ou[r] = to16(d->T + r * 6144, d->Ox + r * H, H, m->aunit[r] * f);
	SYNC(m, u);
	for (int r = u; r < B; r += m->k) {
		int e; uint32_t k;
		float g = dconv(d->Ox + r * H, d->ou[r], r ? d->Ox + (r - 1) * H : NULL, r ? d->ou[r - 1] : 0, (const int16_t *)DPART(p + norm + 2) + 2 * H, DF(p + norm + 2), d->Kc + r * 512 + 256, d->ku[r], z->Z);
		g = to16(z->Z, z->Y, H, g) * 65536.0f;
		int times = 1;
		while (g > 16000.0f) { g *= 0.5f; times *= 2; }		/* the anchor's row is large: the factor would not fit, so it is added in halves */
		k = split(g, &e);
		while (times--) accum_s32(d->X + r * H, z->Y, H, (int)(k >> 1), -(e + 1) > 30 ? 30 : -(e + 1));
	}
}
static void dattention(draft *d, llm *m, int l, int B, int u)
{
	struct mem *b = m->m;
	struct scratch *z = b->u + u;
	const struct wide *W = m->u + u;
	const int p = P_LAYER + l * 12, slots = d->slots, end = d->n + B, T = (end + 31) & ~31;
	const float kunit = DF(p + Q_KN) * (11.3137085f * 32768.0f / 127.0f / 65535.0f);
	const int16_t *expo = (const int16_t *)(at(m, m->h->expo));
	int16_t cs[HD];

	dproduct(m, d, p + Q_QKV, 3072, H, B, d->T, 6144, u);
	for (int r = u; r < B; r += m->k) {
		const float f = m->aunit[r] * DF(p + Q_QKV);
		dcos(d, d->base + d->n + r, cs);
		for (int h = 0; h < NQ; h++) {
			float v = rmsnorm(d->T + r * 6144 + h * HD, f, (const int16_t *)DPART(p + Q_QN), DF(p + Q_QN), 1e-5f, z->Xv, z->Y, HD);
			for (int i = 0; i < HD; i++) z->Bv[i] = z->Y[i] >> 1;
			rope_s16(z->Bv, cs, z->Cv);
			m->qunit[r][h] = quant(z->Cv, b->Q[h / 4][r * 4 + h % 4], HD, 2 * v, &b->QS[h / 4][r * 4 + h % 4]);
		}
		for (int h = 0; h < NK; h++) {
			put_key(d, z, l, h, d->n + r, d->T + r * 6144 + (NQ + h) * HD, f, cs);
			put_value(d, z, l, h, d->n + r, d->T + r * 6144 + (NQ + NK + h) * HD, f);
		}
	}
	SYNC(m, u);
	for (int g = 0; g < NK; g++)
		for (int r0 = 0; r0 < B * 4; r0 += 8) {
			if ((g + r0 / 8) % m->k != u) continue;
			const int rows = B * 4 - r0 < 8 ? B * 4 - r0 : 8;
			for (int t = 0; t < T; t += 32)
				scores_block(b->Q[g][r0], b->QS[g] + r0, rows, d->K[l] + ((size_t)g * slots + t) * HD, d->KS[l] + g * slots + t, W->S + t * 8);
			for (int i = 0; i < rows; i++) {
				const int r = (r0 + i) / 4, h = g * 4 + i % 4;
				int32_t *s = W->S + 8 * (size_t)T;
				int e, sh;
				uint32_t k, sum, mx, ws;
				float f;
				for (int t = 0; t < T; t += 32) COPY((uint8_t *)(s + t), (const uint8_t *)(W->S + t * 8 + i * 32), 128);
				for (int t = end; t < T; t++) s[t] = -(1 << 30);
				k = split(m->qunit[r][h] * kunit * (128.0f / 11.3137085f * 4096.0f), &e);
				sh = -e - 15;
				if (sh < 0) { sh = 0; k = 65535; }
				sum = softmax_s16(s, T, sh, k, expo, W->p);
				ws = weigh_s16(W->p, d->VS[l] + g * slots, W->w, T, &mx);
				f = 16383.0f * rcp((float)(mx ? mx : 1));
				if (f * (float)ws > 4194304.0f) f = 4194304.0f * rcp((float)ws);
				k = split(f, &e);
				ws = split_u14(W->w, T, k, -e, W->hi, W->lo);
				for (int q = 0; q < 4; q++)
					values_block(W->hi, W->lo, ws, T, d->V[l] + ((size_t)g * slots * 4 + (size_t)q * slots) * 32, b->O[r][h] + q * 32);
				m->ounit[r][h] = 32768.0f * DV_UNIT * rcp(f * (float)sum);
			}
		}
	SYNC(m, u);
	for (int r = u; r < B; r += m->k) {
		float big = 1e-30f;
		for (int h = 0; h < NQ; h++) { float v = (float)maxabs_s32(b->O[r][h], HD) * m->ounit[r][h]; big = v > big ? v : big; }
		for (int h = 0; h < NQ; h++) scale_by(b->O[r][h], z->Y + h * HD, HD, m->ounit[r][h] * 32766.0f * rcp(big));
		m->aunit[r] = quant(z->Y, b->A + r * H, H, big * (1.0f / 32766.0f), 0);
	}
	dproduct(m, d, p + Q_O, H, H, B, d->T, 6144, u);
}
static void dforward(draft *d, llm *m, int l, int B, int u)
{
	struct mem *b = m->m;
	struct scratch *z = b->u + u;
	const int p = P_LAYER + l * 12;
	const int16_t *sig = (const int16_t *)(at(m, m->h->sigm));

	pack_rows(m, 0, B, H, u);
	for (int c = 0; c < DI; c += 128) {
		panels_q4(b->A8, b->G, B, H, DPART(p + Q_W13) + 2 * c / 32 * PANEL_BYTES(H), 256, b->TG[0], 256, u, m->k);
		SYNC(m, u);
		for (int r = u; r < B; r += m->k) {
			float f = m->aunit[r] * DF(p + Q_W13);
			for (int j = 0; j < 4; j++) {
				scale_s16_part(b->TG[r] + 64 * j, z->Bv + 32 * j, f * 1024.0f);		/* gate in Q10 */
				scale_s16_part(b->TG[r] + 64 * j + 32, z->Cv + 32 * j, f * 1024.0f);
			}
			swish_s16(z->Bv, 128, 1, sig, z->Xv);
			mulr12_s16(z->Xv, z->Cv, b->P[r] + c, 128);
		}
		SYNC(m, u);
	}
	for (int r = u; r < B; r += m->k) m->aunit[r] = quant(b->P[r], b->A + r * DI, DI, 4096.0f / 1048576.0f, 0);
	dproduct(m, d, p + Q_W2, H, DI, B, d->T, 6144, u);
}

/* natural logarithm and exponential, a few bits are enough here */
static float ln(float x) { uint32_t i = i_of(x); int e = (int)(i >> 23) - 127; float f = f_of((i & 0x7fffff) | 0x3f800000); return 0.6931472f * (float)e + (-1.7417939f + (2.8212026f + (-1.4699568f + (0.44717955f - 0.056570851f * f) * f) * f) * f); }
static float ex(float x) { if (x < -60) return 0; if (x > 60) x = 60; float t = x * 1.4426950f; int i = (int)(t < 0 ? t - 1 : t); float f = t - (float)i; return f_of((uint32_t)(i + 127) << 23) * (1.0f + f * (0.6951786f + f * (0.2276396f + f * 0.0771818f))); }

int draft_tree(draft *d, llm *m, int anchor, int B, int nodes, int32_t *tok, int8_t *parent, int u)
{
	struct mem *b = m->m;
	struct scratch *z = b->u + u;
	const int P = d->vocab / 32;
	static float lp[DB][16][16], sum_[DB][512 + 1];
	static int32_t val[DB][16], most[DB][512 + 1];
	static int found;

	SYNC_ALL(m, u);
	if (!u) m->k = m->units;
	SYNC_ALL(m, u);
	if (!u) {
		embed(m, anchor, d->X, z->Y); shift_s32(d->X, H, 4);		/* 16 bits behind the point: the anchor's row grows past 2000 */
	}
	if (u == m->k - 1) { embed(m, d->mask, d->X + H, z->Y); shift_s32(d->X + H, H, 4); for (int r = 2; r < B; r++) COPY((uint8_t *)(d->X + r * H), (const uint8_t *)(d->X + H), 4 * H); }
	DSTART
	SYNC(m, u);
	if (!u) dumpx("embed", d->X, B, H, H, 0, 1 / 65536.0f);
	for (int l = 0; l < DL; l++) {
		side_in(d, m, l, Q_INORM, B, u);
		DSTAGE(0)
		dattention(d, m, l, B, u);
		DSTAGE(1)
		if (!u) dumpx("o", d->T, B, 6144, H, m->aunit, DF(P_LAYER + l * 12 + Q_O));
		side_out(d, m, l, Q_INORM, B, DF(P_LAYER + l * 12 + Q_O), u);
		SYNC(m, u);
		if (!u) dumpx("mid", d->X, B, H, H, 0, 1 / 65536.0f);
		side_in(d, m, l, Q_PNORM, B, u);
		DSTAGE(0)
		dforward(d, m, l, B, u);
		DSTAGE(2)
		side_out(d, m, l, Q_PNORM, B, DF(P_LAYER + l * 12 + Q_W2), u);
		SYNC(m, u);
		if (!u) dumpx("end", d->X, B, H, H, 0, 1 / 65536.0f);
	}
	for (int r = u; r < B; r += m->k) {
		float f = rmsnorm(d->X + r * H, 1 / 65536.0f, (const int16_t *)DPART(P_NORM), DF(P_NORM), 1e-5f, z->Xv, z->Y, H);
		m->aunit[r] = quant(z->Y, b->A + r * H, H, f, 0);
	}
	dproduct(m, d, P_SELH, 256, H, B, d->T, 6144, u);
	for (int r = u; r < B; r += m->k) {
		d->ku[r] = to16(d->T + r * 6144, d->Kc + r * 512, 256, m->aunit[r] * DF(P_SELH));
		for (int k = 0; k < 16; k++) { val[r][k] = INT32_MIN; d->cand[r][k] = 0; }
	}
	DSTAGE(0)
	/* the 16 best columns of every row; of each 256 columns also the largest and the sum of exp(x - largest) */
	for (int t = 0; t < P; t += 8) {
		panels_q4(b->A8, b->G, B, H, head_panel(m, t * 32), 256, b->TG[0], 256, u, m->k);
		SYNC(m, u);
		for (int r = u; r < B; r += m->k) {
			const int32_t *x = b->TG[r];
			int e, sh; uint32_t q;
			if (!r) continue;
			q = split(16.0f * m->aunit[r] * m->h->fhead * 4096.0f, &e); sh = -e - 15; if (sh < 0) { sh = 0; q = 65535; }
			sum_[r][t / 8] = (float)softmax_s16(x, 256, sh, q, (const int16_t *)(at(m, m->h->expo)), m->u[u].p);
			most[r][t / 8] = max_s32(x, 256);
			if (most[r][t / 8] <= val[r][15]) continue;
			for (int c = 0; c < 256; c += 32) {
				if (!any_above(x + c, val[r][15])) continue;
				for (int i = c; i < c + 32; i++) {
					int k = 15;
					if (x[i] <= val[r][k]) continue;
					for (; k && val[r][k - 1] < x[i]; k--) { val[r][k] = val[r][k - 1]; d->cand[r][k] = d->cand[r][k - 1]; }
					val[r][k] = x[i]; d->cand[r][k] = t * 32 + i;
				}
			}
		}
		SYNC(m, u);
	}
	DSTAGE(3)
	for (int r = u; r < B; r += m->k) {
		const float f = 16.0f * m->aunit[r] * m->h->fhead;
		float part = 0, all = 0;
		if (!r) continue;
		for (int t = 0; t < P / 8; t++) all += sum_[r][t] * (1.0f / 32767.0f) * ex((float)(most[r][t] - val[r][0]) * f);
		for (int k = 0; k < 16; k++) { d->logit[r][k] = (float)val[r][k] * f; part += ex((float)(val[r][k] - val[r][0]) * f); }
		d->mass[r] = ln(part) - ln(all > part ? all : part);
	}
	SYNC(m, u);
	DSTAGE(4)
	/* how well each candidate follows each of the row before: a product of three small vectors */
	const int8_t *pr = (const int8_t *)DPART(P_PRED), *su = (const int8_t *)DPART(P_SUCC);
	for (int r = u; r < B; r += m->k)
		for (int a = 0; r && a < (r == 1 ? 1 : 16); a++) {
			float s[16], mx = -1e30f, e = 0;
			int32_t dot[16];
			follow16(pr + (size_t)(r == 1 ? anchor : d->cand[r - 1][a]) * 256, d->Kc + r * 512, su, d->cand[r], dot);
			for (int c = 0; c < 16; c++) { s[c] = d->logit[r][c] + (float)dot[c] * 256.0f * d->ku[r] * DF(P_PRED) * DF(P_SUCC); mx = s[c] > mx ? s[c] : mx; }
			for (int c = 0; c < 16; c++) e += ex(s[c] - mx);
			e = ln(e);
			for (int c = 0; c < 16; c++) lp[r][a][c] = s[c] - mx - e + d->mass[r];
		}
	SYNC(m, u);
	DSTAGE(5)
	if (!u) {	/* the likeliest nodes, best first */
		static struct { float v; int from, depth, c; } open[16 * 32];
		int no = 0, n = 0, depth[32] = { 0 }, which[32] = { 0 };
		tok[0] = anchor; parent[0] = -1;
		for (int c = 0; c < 16; c++) { open[no].v = lp[1][0][c]; open[no].from = 0; open[no].depth = 1; open[no++].c = c; }
		while (n < nodes && no) {
			int i = 0;
			for (int j = 1; j < no; j++) if (open[j].v > open[i].v) i = j;
			float v = open[i].v; n++;
			tok[n] = d->cand[open[i].depth][open[i].c]; parent[n] = (int8_t)open[i].from; depth[n] = open[i].depth; which[n] = open[i].c;
			open[i] = open[--no];
			if (depth[n] + 1 < B) for (int c = 0; c < 16; c++) { open[no].v = v + lp[depth[n] + 1][which[n]][c]; open[no].from = n; open[no].depth = depth[n] + 1; open[no++].c = c; }
		}
		found = n + 1;
	}
	DSTAGE(6)
	SYNC_ALL(m, u);
	return found;
}
