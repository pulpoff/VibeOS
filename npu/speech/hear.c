/* SPDX-License-Identifier: GPL-3.0-or-later */
// hear.c: log-mel, subsampling by 8, conformer layers, CTC or transducer greedy decoding; see hear.h
#include "hear.h"
#include "letters.h"
#include <string.h>
#define DO(op, ...) do { u64 t0_ = stt_clock(); __VA_ARGS__; s->t[op] += stt_clock() - t0_; } while (0)
#define LAYER ((int)(l - s->h->l))
#define AT(t, o) ((const t *)(s->b + (o)))
#define UP(n, a) (((n) + (a) - 1) & ~((a) - 1))
static int min(int a, int b) { return a < b ? a : b; }
static int max(int a, int b) { return a > b ? a : b; }

u32 stt_plan(stt *s, const void *file, void *work)
{
	const hdr *h = file;
	u32 o = 0;
	memset(s, 0, sizeof(*s)); s->h = h; s->b = file;
	s->F1 = (h->nmel + 1) / 2; s->F2 = (s->F1 + 1) / 2; s->F3 = (s->F2 + 1) / 2; s->block = h->tmax;
	int T = h->tmax, D = h->D, K = D / h->H, C = h->C, T32 = UP(T, 32), nh = max(h->head.n, h->jout.n);
#define TAKE(p, n) (s->p = (void *)((u8 *)work + o), o += UP((u32)((n) * sizeof(*s->p)), 128))
	TAKE(lm, 8 * T * h->nmel + 32 * h->nmel); TAKE(mel, 8 * T * h->nmel);
	TAKE(r0, 4 * s->F1 * C); TAKE(r1, 4 * s->F2 * C); TAKE(px, s->F2 * C); TAKE(flat, s->F3 * C); TAKE(zero, max(D, C));
	TAKE(x, T * D); TAKE(y, T * D); TAKE(z, T * max(4 * D, s->F3 * C)); TAKE(q, T * D); TAKE(k, T * D); TAKE(v, T * D); TAKE(av, T * D);
	TAKE(mulk, T32); TAKE(rk, K); TAKE(mxk, K);
	TAKE(re, 256); TAKE(im, 256); TAKE(pw, 257); TAKE(acc, 32 * T); TAKE(score, T * (T32 + 64)); TAKE(bzero, 32);
	TAKE(a, max(T * 4 * D, s->F2 * C)); TAKE(two, T * 32);  TAKE(au, T * D); TAKE(av8, T * D); TAKE(ak, T * D); TAKE(p, T * T32); TAKE(p2, T * T32);
	TAKE(kp, T32 * K); TAKE(vp, UP(T, 8) * K); TAKE(rq, T); TAKE(rv, max(T, s->F2)); TAKE(ri, max(T, s->F2)); TAKE(rw, T); TAKE(rw2, T);
	TAKE(pk, (UP(T, 8) + 8) * max(4 * D, s->F3 * C));
	TAKE(only, nh);
	TAKE(cell, h->hid * 2); TAKE(hs, h->hid * 2); TAKE(in, h->hid * 2); TAKE(gate, h->hid * 4);
	TAKE(je, T * h->jenc.n); TAKE(jp, h->jenc.n); TAKE(js, h->jenc.n); TAKE(jo, nh); TAKE(ids, 4 * T);
	if (work) { memset(s->only, 0, 2 * nh); memset(s->zero, 0, 2 * max(D, C)); memset(s->bzero, 0, 128); }
	return o;
}

/* the scale that brings a largest magnitude m to 127: x * R / 2^(15 + e) */
static int scale8(int m, int *R)
{
	int e = 0;
	if (m < 254) m = 254;
	while (254 << e < m) e++;
	*R = (127u << (15 + e)) / m;
	return e;
}

static void rowset(stt *s, rowq *q, float f, s32 sum) { int r, t = split15(f, &r) - 15; if (t < 0) { t = 0; r = 32767; s->clamped++; } q->corr = 128 * sum; q->r = r; q->sh = t; }

/* rows of 16-bit numbers to 8 bit, one scale a row */
static void quant(const s16 *x, int ld, int m, int k, s8 *a, int lda, rowin *r)
{
	for (int i = 0; i < m; i++, r++) {
		int mx = max(maxabs_s16(x + i * ld, k), 254);
		r->e = scale8(mx, &r->R); r->f = mx * (1 / 127.f); r->sum = quant_s16_s8(x + i * ld, k, r->R, r->e, a + i * lda);
	}
}
/* the second pass of a wide product: what the bytes a left over goes to b, in a unit 2^e finer */
static void rest(const s16 *x, int ld, int m, int k, const s8 *a, int lda, s8 *b, int ldb, rowin *r)
{
	for (int i = 0; i < m; i++, r++) { r->sum = rest_s16_s8(x + i * ld, k, r->R, r->e, a + i * lda, b + i * ldb); r->f = r->f * f_of((127 - r->e) << 23); }
}

/* matrix product with constant weights: bytes a[m][lda] with their rows' units, to 16-bit rows; part 1 adds to what part 0 wrote */
static void fcrun(stt *s, const fc *f, const s8 *a, int lda, const rowin *r, int m, s16 *y, int ld, int part)
{
	rowq *q = s->rv;
	for (int i = 0; i < m; i++) rowset(s, q + i, f->f * r[i].f * (1 / 16.f), r[i].sum);
	const u8 *w = AT(u8, f->w); const u32 pan = 32 * f->k;
	soon(w, pan);
	DO(OP_QUANT, pack8(a, lda, m, f->k, s->pk));
	for (u32 c = 0; c < f->n; c += 32, w += pan) {
		DO(OP_MATMUL, matmul_p8(s->pk, m, f->k, w, s->acc, c + 32 < f->n ? w + pan : 0));
		if (!part) DO(OP_REQUANT, requant_s32_s16(s->acc, m, q, AT(s16, f->mul) + c, AT(s32, f->bias) + c, y + c, ld));
		else DO(OP_REQUANT, requant_s32_s16(s->acc, m, q, AT(s16, f->mul) + c, s->bzero, s->two, 32); for (int i = 0; i < m; i++) add_s16(y + i * ld + c, s->two + i * 32, 32, y + i * ld + c));
	}
	s->mac[OP_MATMUL] += (u64)m * f->k * f->n;
}
static void fcq(stt *s, const fc *f, const s16 *x, int ld, int m, s16 *y, int ldy)
{
	int k = f->k;
	DO(OP_QUANT, quant(x, ld, m, k, s->a, k, s->ri)); fcrun(s, f, s->a, k, s->ri, m, y, ldy, 0);
	if (f->wide) { DO(OP_QUANT, rest(x, ld, m, k, s->a, k, s->a, k, s->ri)); fcrun(s, f, s->a, k, s->ri, m, y, ldy, 1); }
}

static int logmel(stt *s, const s16 *pcm, int n)
{
	const hdr *h = s->h; const s32 *win = AT(s32, h->win); const u8 *rev = AT(u8, h->rev);
	int m = min(n / 160, 8 * h->tmax), t, l, i, c; s32 u[32]; s16 mean[256], mul[256];
	for (t = 0; t < m; t += 32) {
		for (l = 0; l < 32; l++) for (i = 0; i < 512; i++) {	/* pre-emphasis 0.97 and the window, one frame a lane */
			int p = (t + l) * 160 - 200 + i; s32 v = 0;
			if (i < 400 && p >= 0 && p < n) v = pcm[p] * 16384 - (p ? pcm[p - 1] * 15892 : 0);
			if (i < 400) v = ((s64)v * win[i]) >> 31;
			(i & 1 ? s->im : s->re)[rev[i >> 1]][l] = v;
		}
		fft256_s32(s->re, s->im, AT(s32, h->tw)); split_s32(s->re, s->im, AT(s32, h->tw), s->pw, u);
		mel_s32((const s32 (*)[32])s->pw, u, AT(s32, h->melw), AT(u16, h->band), h->nmel, AT(s16, h->lg), s->lm + t * h->nmel, h->nmel);
	}
	/* every band to mean 0 and deviation 1 over the whole utterance, Q11 */
	for (c = 0; c < (int)h->nmel; c++) {
		s32 a = 0; s64 q = 0;
		for (t = 0; t < m; t++) { s32 v = s->lm[t * h->nmel + c]; a += v; q += v * v; }
		mean[c] = (a + (a < 0 ? -m / 2 : m / 2)) / m;
		s64 d = q * m - (s64)a * a;
		float var = m > 1 ? (float)d * rcp((float)m) * rcp((float)(m - 1)) : 1, g = 2 * 1024 * rsqrt(var + 1) * 4096;
		mul[c] = min((int)g, 32767);
	}
	norm_s16(s->lm, h->nmel, m, h->nmel, mean, mul, s->mel);
	return m;
}

/* one time row of a 3x3 stride-2 depthwise convolution over channel-last pixels; rows is a ring of four */
static void dwrow(stt *s, const dw *d, const s16 *ring, int F, int T, int t, int Fo, s16 *y)
{
	const s16 *p[9]; int C = s->h->C;
	for (int f = 0; f < Fo; f++) {
		for (int i = 0; i < 9; i++) {
			int a = 2 * t - 1 + i / 3, b = 2 * f - 1 + i % 3;
			p[i] = a < 0 || a >= T || b < 0 || b >= F ? s->zero : ring + ((a & 3) * F + b) * C;
		}
		dwconv_s16(p, AT(s16, d->w), AT(s32, d->b), C, d->sh, y + f * C);
	}
	s->mac[OP_SUB] += 9 * C * Fo;
}

static int subsample(stt *s, int m)
{
	const hdr *h = s->h; int C = h->C, T1 = (m + 1) / 2, T2 = (T1 + 1) / 2, T3 = (T2 + 1) / 2, n1 = 0, n2 = 0, t, f, i, M = h->nmel, K = s->F3 * C;
	const s16 *mel = s->mel; s16 v[9]; s8 *hi = (s8 *)s->z;
	for (t = 0; t < T3; t++) {
		for (; n2 < min(2 * t + 2, T2); n2++) {
			for (; n1 < min(2 * n2 + 2, T1); n1++) for (f = 0; f < s->F1; f++) {
				for (i = 0; i < 9; i++) { int a = 2 * n1 - 1 + i / 3, b = 2 * f - 1 + i % 3; v[i] = a < 0 || a >= m || b < 0 || b >= M ? 0 : mel[a * M + b]; }
				conv0_s16(v, AT(s16, h->s0.w), AT(s32, h->s0.b), C, h->s0.sh, s->r0 + ((n1 & 3) * s->F1 + f) * C);
			}
			if (n2 < T1) TAP("c0", 2 * n2, s->r0 + (2 * n2 & 3) * s->F1 * C, s->F1, C, C);
			dwrow(s, &h->s2, s->r0, s->F1, T1, n2, s->F2, s->px); TAP("c2", n2, s->px, s->F2, C, C);
			fcq(s, &h->s3, s->px, C, s->F2, s->r1 + (n2 & 3) * s->F2 * C, C); relu_s16(s->r1 + (n2 & 3) * s->F2 * C, s->F2 * C); TAP("c3", n2, s->r1 + (n2 & 3) * s->F2 * C, s->F2, C, C);
		}
		dwrow(s, &h->s5, s->r1, s->F2, T2, t, s->F3, s->px); TAP("c5", t, s->px, s->F3, C, C);
		fcq(s, &h->s6, s->px, C, s->F3, s->flat, C); relu_s16(s->flat, K); TAP("c6", t, s->flat, s->F3, C, C);
		/* the bytes of all frames wait in z, both parts, for one big product at the end */
		quant(s->flat, K, 1, K, hi + t * K, K, s->rw + t);
		s->rw2[t] = s->rw[t]; rest(s->flat, K, 1, K, hi + t * K, K, hi + (T3 + t) * K, K, s->rw2 + t);
	}
	s->mac[OP_SUB] += 9 * C * s->F1 * T1;
	fcrun(s, &h->so, hi, K, s->rw, T3, s->x, h->D, 0);
	if (h->so.wide) fcrun(s, &h->so, hi + T3 * K, K, s->rw2, T3, s->x, h->D, 1);
	return T3;
}

static void lnorm(stt *s, const norm *n, int m, s16 *y)
{
	int D = s->h->D;
	DO(OP_NORM, for (int i = 0; i < m; i++) layernorm_s16(s->x + i * D, D, AT(s16, n->g), AT(s32, n->b), n->eps, n->sh, y + i * D));
}

/* x += linear2(swish(linear1(norm(x)))), a block of rows at a time so the wide middle stays in fast memory */
static void feed(stt *s, const norm *n, const fc *a, const fc *b, int shl, int T, int i_, const char *const *name)
{
	int D = s->h->D; (void)i_; (void)name;
	lnorm(s, n, T, s->y); TAP(name[0], i_, s->y, T, D, D);
	for (int i = 0; i < T; i += s->block) {
		int m = min(s->block, T - i);
		fcq(s, a, s->y + i * D, D, m, s->z, a->n); TAP(name[1], i_, s->z, m, a->n, a->n);
		DO(OP_SWISH, swish_s16(s->z, m * a->n, shl, AT(s16, s->h->sig), s->z));
		fcq(s, b, s->z, a->n, m, s->q, D);
		DO(OP_ADD, add_s16(s->x + i * D, s->q, m * D, s->x + i * D));
	}
}

static void attention(stt *s, const layer *l, int T)
{
	const hdr *h = s->h;
	int D = h->D, H = h->H, K = D / H, T32 = UP(T, 32), T8 = UP(T, 8), ld = T32 + 64, off = h->tmax - 1, i, j, c, g, e, R, m, lo, hi = 254, part;
	s32 *sc = s->score + 32;
	float inv, kunit;

	lnorm(s, &l->n2, T, s->y); TAP("n2", LAYER, s->y, T, D, D);
	DO(OP_QUANT, quant(s->y, D, T, D, s->a, D, s->ri));
	for (part = 0; ; part++) {
		fcrun(s, &l->q, s->a, D, s->ri, T, s->q, D, part); fcrun(s, &l->k, s->a, D, s->ri, T, s->k, D, part); fcrun(s, &l->v, s->a, D, s->ri, T, s->v, D, part);
		if (part || !l->q.wide) break;
		DO(OP_QUANT, rest(s->y, D, T, D, s->a, D, s->a, D, s->ri));
	}
	TAP("k", LAYER, s->k, T, D, D); TAP("v", LAYER, s->v, T, D, D);
	/* the score of frame i for frame j is (q_i + u) k_j + (q_i + v) p_(i-j) */
	DO(OP_ADD, for (i = 0; i < T; i++) { add_s16(s->q + i * D, AT(s16, l->bv), D, s->y + i * D); add_s16(s->q + i * D, AT(s16, l->bu), D, s->q + i * D); });
	TAP("q", LAYER, s->q, T, D, D); TAP("q", LAYER, s->y, T, D, D);
	/* keys become the columns of a matrix, each frame with its own scale */
	DO(OP_QUANT, for (i = 0; i < T; i++) { m = max(maxabs_s16(s->k + i * D, D), 254); e = scale8(m, &R); quant_s16_s8(s->k + i * D, D, R, e, s->ak + i * D); s->ri[i].f = m; hi = max(hi, m); });
	inv = rcp((float)hi); kunit = hi * (1 / 127.f);
	for (i = 0; i < T32; i++) s->mulk[i] = i < T ? min((int)(s->ri[i].f * inv * 32768), 32767) : 0;
	for (g = 0; g < H; g++) {
		DO(OP_ATT_PACK, pack_k_u8(s->ak + g * K, D, T, K, s->kp); memset(s->score, 0, 4 * T * ld));
		s8 *pq = s->pk, *pv = s->pk + T8 * K;
		DO(OP_QUANT, quant(s->q + g * K, D, T, K, s->au, K, s->rw); quant(s->y + g * K, D, T, K, s->av8, K, s->rw2));
		for (part = 0; ; part++) {
			for (i = 0; i < T; i++) { rowset(s, s->rq + i, l->fac * kunit * s->rw[i].f, s->rw[i].sum); rowset(s, s->rv + i, l->fbd * s->rw2[i].f, s->rw2[i].sum); }
			DO(OP_ATT_PACK, pack8(s->au, K, T, K, pq); pack8(s->av8, K, T, K, pv));
			for (c = 0; c < T32; c += 32) {
				DO(OP_ATT_MATMUL, matmul_p8(pq, T, K, s->kp + c * K, s->acc, 0));
				DO(OP_ATT_REQUANT, requant_add_s32(s->acc, T, s->rq, s->mulk + c, sc + c, ld));
			}
			s->mac[OP_ATT_MATMUL] += (u64)T * T32 * K;
			/* column c of the table is position tmax-1-c, so row i finds frame j in column tmax-1-i+j: one row down, one column along */
			for (c = 0; c < (int)h->P; c += 32) {
				int i0 = max(0, off - 31 - c), i1 = min(T, off + T - c), i8 = i0 & ~7;
				if (i0 >= i1) continue;
				DO(OP_ATT_MATMUL, matmul_p8(pv + i8 * K, i1 - i8, K, AT(u8, l->pos) + (g * h->P + c) * K, s->acc, c + 32 < (int)h->P ? AT(u8, l->pos) + (g * h->P + c + 32) * K : 0));
				DO(OP_ATT_REQUANT, requant_add_s32(s->acc + 32 * (i0 - i8), i1 - i0, s->rv + i0, AT(s16, l->pmul) + g * h->P + c, sc + i0 * ld + c - off + i0, ld + 1));
				s->mac[OP_ATT_MATMUL] += (u64)(i1 - i0) * 32 * K;
			}
			if (part || !l->wq) break;
			DO(OP_QUANT, rest(s->q + g * K, D, T, K, s->au, K, s->au, K, s->rw); rest(s->y + g * K, D, T, K, s->av8, K, s->av8, K, s->rw2));
		}
		DO(OP_ATT_PACK, maxabs_cols_s16(s->v + g * K, D, T, K, s->mxk);
			for (lo = 32767, hi = 254, c = 0; c < K; c++) { m = max(s->mxk[c], 254); lo = min(lo, m); hi = max(hi, m); }
			e = scale8(lo, &R); inv = rcp((float)hi);
			for (c = 0; c < K; c++) { m = max(s->mxk[c], 254); s->rk[c] = (127u << (15 + e)) / m; s->mxk[c] = min((int)(m * inv * 32768), 32767); }
			pack_v_u8(s->v + g * K, D, T, K, s->rk, e, s->vp, 8));
		/* probabilities as bytes, divided by their own sum, so their unit falls out */
		DO(OP_SOFTMAX, for (i = 0; i < T; i++) {
			s32 su[2]; float u;
			for (j = T; j < T32; j++) sc[i * ld + j] = -(1 << 29);
			softmax_s32(sc + i * ld, T32, AT(s16, h->ex), s->p + i * T32, s->p2 + i * T32, su);
			u = l->fav * (1 / 16.f) * (hi * (1 / 127.f)) * rcp(l->wp ? su[0] + su[1] * (1 / 128.f) : (float)su[0]);
			rowset(s, s->rq + i, u, su[0]); rowset(s, s->rv + i, u * (1 / 128.f), su[1]);
		});
		s8 *p2 = s->pk + T8 * T8;
		DO(OP_ATT_PACK, pack8(s->p, T32, T, T8, s->pk); if (l->wp) pack8(s->p2, T32, T, T8, p2));
		for (c = 0; c < K; c += 32) {
			DO(OP_ATT_MATMUL, matmul_p8(s->pk, T, T8, s->vp + c * T8, s->acc, 0));
			DO(OP_ATT_REQUANT, requant_s32_s16(s->acc, T, s->rq, s->mxk + c, s->bzero, s->av + g * K + c, D));
			if (!l->wp) continue;
			DO(OP_ATT_MATMUL, matmul_p8(p2, T, T8, s->vp + c * T8, s->acc, 0));
			DO(OP_ATT_REQUANT, requant_s32_s16(s->acc, T, s->rv, s->mxk + c, s->bzero, s->two, 32); for (i = 0; i < T; i++) add_s16(s->av + i * D + g * K + c, s->two + i * 32, 32, s->av + i * D + g * K + c));
		}
		s->mac[OP_ATT_MATMUL] += (u64)T * T8 * K << l->wp;
	}
	fcq(s, &l->o, s->av, D, T, s->y, D);
	DO(OP_ADD, add_s16(s->x, s->y, T * D, s->x));
}

static void convolution(stt *s, const layer *l, int T)
{
	const hdr *h = s->h; int D = h->D, i, j; const s16 *p[9];
	lnorm(s, &l->n3, T, s->y); TAP("n3", LAYER, s->y, T, D, D);
	fcq(s, &l->c1, s->y, D, T, s->z, 2 * D); TAP("glu", LAYER, s->z, T, 2 * D, D);
	DO(OP_GLU, for (i = 0; i < T; i++) glu_s16(s->z + 2 * i * D, s->z + (2 * i + 1) * D, D, AT(s16, h->sig), s->q + i * D));
	DO(OP_DWCONV, for (i = 0; i < T; i++) {
		for (j = 0; j < 9; j++) p[j] = i + j < 4 || i + j - 4 >= T ? s->zero : s->q + (i + j - 4) * D;
		dwconv_s16(p, AT(s16, l->dw.w), AT(s32, l->dw.b), D, l->dw.sh, s->y + i * D);
	});
	s->mac[OP_DWCONV] += 9 * D * T; TAP("dw", LAYER, s->y, T, D, D);
	DO(OP_SWISH, swish_s16(s->y, T * D, l->shc, AT(s16, h->sig), s->y));
	fcq(s, &l->c2, s->y, D, T, s->z, D);
	DO(OP_ADD, add_s16(s->x, s->z, T * D, s->x));
}

int stt_encode(stt *s, const s16 *pcm, int n)
{
	int T, m, D = s->h->D; (void)D;
	DO(OP_MEL, m = logmel(s, pcm, n));
	if (m < 1) return 0;
	TAP("mel", 0, s->mel, m, s->h->nmel, s->h->nmel);
	u64 t1 = stt_clock(), old[OP_N], m1 = s->mac[OP_MATMUL];
	memcpy(old, s->t, sizeof(old));
	T = subsample(s, m);
	memcpy(s->t, old, sizeof(old)); s->t[OP_SUB] += stt_clock() - t1; s->mac[OP_SUB] += s->mac[OP_MATMUL] - m1; s->mac[OP_MATMUL] = m1;	/* counted as one operation */
	TAP("x0", 0, s->x, T, D, D);
	for (int i = 0; i < (int)s->h->L; i++) {
		const layer *l = &s->h->l[i];
		feed(s, &l->n1, &l->f1a, &l->f1b, l->sh1, T, i, (const char *const[]){ "n1", "a1" }); TAP("r1", i, s->x, T, D, D);
		attention(s, l, T); TAP("av", i, s->av, T, D, D); TAP("r2", i, s->x, T, D, D);
		convolution(s, l, T); TAP("r3", i, s->x, T, D, D);
		feed(s, &l->n4, &l->f2a, &l->f2b, l->sh2, T, i, (const char *const[]){ "n4", "a2" }); TAP("r4", i, s->x, T, D, D);
		lnorm(s, &l->n5, T, s->x); TAP("norm_out", i, s->x, T, D, D);
	}
	return T;
}

/* one LSTM step from in[0..hid] (a token's row or the layer below), then the joint's half that depends on the text so far */
static void predict(stt *s, int tok)
{
	const hdr *h = s->h; int H = h->hid;
	memcpy(s->in, AT(s16, h->emb) + tok * H, 2 * H);
	for (int l = 0; l < (int)h->nlstm; l++) {
		memcpy(s->in + H, s->hs + l * H, 2 * H);
		fcq(s, &h->lstm[l], s->in, 2 * H, 1, s->gate, 4 * H);
		lstm_s16(s->gate, H, h->cq, AT(s16, h->sig), s->cell + l * H, s->hs + l * H);
		memcpy(s->in, s->hs + l * H, 2 * H);
	}
	fcq(s, &h->jpred, s->in, H, 1, s->jp, h->jpred.n);
}

static int transducer(stt *s, int T)
{
	const hdr *h = s->h; int t = 0, k = 0, held = 0, J = h->jenc.n, V = h->vocab, d, y;
	fcq(s, &h->jenc, s->x, h->D, T, s->je, J);
	memset(s->cell, 0, 4 * h->hid); memset(s->hs, 0, 4 * h->hid);
	predict(s, V);
	while (t < T && k < 4 * (int)h->tmax) {
		add_s16(s->je + t * J, s->jp, J, s->js); relu_s16(s->js, J);
		fcq(s, &h->jout, s->js, J, 1, s->jo, h->jout.n);
		y = argmax_s16(s->jo, V + 1);
		d = h->ndur ? argmax_s16(s->jo + V + 1, h->ndur) : y == V;
		if (y != V) { s->ids[k++] = y; predict(s, y); held++; }
		if (!d && (y == V || held >= 10)) d = 1;	/* never stand still */
		if (d) held = 0;
		t += d;
	}
	return k;
}

/* pieces that may not come get the least number there is, added twice so that nothing brings them back */
void stt_only(stt *s, const char *language)
{
	const hdr *h = s->h; const u32 *o = AT(u32, h->pieces); const u8 *tx = AT(u8, h->text); int l = 0, N = sizeof LETTERS / sizeof *LETTERS;
	while (l < N && !(language[0] == LETTERS[l].code[0] && language[1] == LETTERS[l].code[1] && !language[2])) l++;
	for (u32 i = 0; i < h->vocab; i++) {
		int ok = 1;
		for (u32 a = o[i], n; l < N && a < o[i + 1] && ok; a += n) {
			const u8 c = tx[a]; n = c < 128 ? 1 : c < 224 ? 2 : c < 240 ? 3 : 4;
			if (c < 128) { ok = !((c | 32) >= 'a' && (c | 32) <= 'z') || LETTERS[l].latin; continue; }
			if (n != 2) continue;				/* no letter of these languages: a dash, a quotation mark */
			ok = (c == 0xc2) && tx[a + 1] != 0xbf && tx[a + 1] != 0xa1;	/* signs, but Spanish has two of its own */
			for (const u8 *p = (const u8 *)LETTERS[l].letters; *p && !ok; p += 2) ok = p[0] == c && p[1] == tx[a + 1];
		}
		s->only[i] = ok ? 0 : -32768;
	}
}

/* log2, add and multiply only, so that every machine says the same; good to 0.001 */
static float log2_(float v) { const u32 b = i_of(v); const float m = f_of((b & 0x7fffff) | 0x3f800000) - 1; return (int)(b >> 23) - 127 + m * (1.4425449f + m * (-0.7181452f + m * (0.4575485f + m * (-0.2779042f + m * (0.1217970f - m * 0.0258440f))))); }

static int ctcgreedy(stt *s, int T)
{
	const hdr *h = s->h; int V = h->vocab, last = V, k = 0; float doubt = 0; const s16 *ex = AT(s16, h->ex); const int step = h->sure * 16 * 4096;	/* of the table of exp(-x), sixteen to one, in 1/4096 */
	for (int t = 0; t < T; t += 8) {
		int m = min(8, T - t);
		fcq(s, &h->head, s->x + t * h->D, h->D, m, s->z, h->head.n); TAP("head", 0, s->z, m, h->head.n, V + 1);
		for (int i = 0; i < m; i++) for (int j = 0; j < 2; j++) add_s16(s->z + i * h->head.n, s->only, h->head.n, s->z + i * h->head.n);
		for (int i = 0; i < m && step; i++) {		/* the best against all others together */
			const s16 *z = s->z + i * h->head.n; const int top = z[argmax_s16(z, V + 1)], far = 16 * 16 * 4096 / step; int all = 0;
			for (int c = 0; c <= V; c++) if (top - z[c] < far) { const int x = (top - z[c]) * step, n = x >> 12; all += ex[n] + (ex[256 + n] * (x & 4095) >> 12); }
			doubt += log2_(all) - 15;
		}
		for (int i = 0; i < m; i++) { int y = argmax_s16(s->z + i * h->head.n, V + 1); if (y != V && y != last) s->ids[k++] = y; last = y; }
	}
	s->sure = -doubt * rcp((float)(T > 0 ? T : 1));
	return k;
}

int stt_run(stt *s, const s16 *pcm, int n, int ctc, char *text, int cap)
{
	const hdr *h = s->h; const u32 *o = AT(u32, h->pieces); const char *tx = AT(char, h->text); s->sure = 0;
	int T = stt_encode(s, pcm, n), k = 0, len = 0;
	u64 t0 = stt_clock(), m0 = s->mac[OP_MATMUL], old[OP_N];
	memcpy(old, s->t, sizeof(old));
	if (T) k = ctc || !h->hid ? ctcgreedy(s, T) : transducer(s, T);
	/* the head is counted as one operation of its own */
	memcpy(s->t, old, sizeof(old));
	int op = ctc || !h->hid ? OP_HEAD : OP_DECODE;
	s->t[op] += stt_clock() - t0; s->mac[op] += s->mac[OP_MATMUL] - m0; s->mac[OP_MATMUL] = m0;
	for (int i = 0; i < k; i++) {
		const char *p = tx + o[s->ids[i]]; int b = o[s->ids[i] + 1] - o[s->ids[i]];
		if (b && *p == ' ' && (!len || (b > 1 && strchr(".,?!", p[1])))) p++, b--;	/* no space before a stop */
		if (len + b >= cap) break;
		memcpy(text + len, p, b); len += b;
	}
	text[len] = 0;
	return len;
}
