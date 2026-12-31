/* SPDX-License-Identifier: GPL-3.0-or-later */
/* eye.c: LFM3-VL's vision encoder in integers, part of llm.c (it uses its small helpers).  The rows are patches of the picture; between the
 * products every row carries 16-bit numbers and one float, its unit.  The weights have 8 bits. */
#include "eye.h"

#ifdef EYEDUMP
#include <stdio.h>
FILE *eyedump;
#endif
enum { EH = 1024, EI = 2560, EQ = 16, EK = 8, ED = 64, EB = 128 };	/* width; inner width; heads; key heads; head; rows of a block */
struct eye {
	const struct eye_head *h;
	const uint8_t *f, *f2;
	int k, H, W, N, T;		/* units; patches down, across, all, rounded up to 32 */
	float aunit[EYE_MAX], zunit[EYE_MAX], big[EYE_MAX], ounit[EYE_MAX][EQ], qunit[EYE_MAX][EQ], kx[EYE_MAX][EK], vx[EYE_MAX][EK], top[2];
	int32_t qs[EK][EYE_MAX * 2];
	uint16_t KS[EK][EYE_MAX] __attribute__((aligned(128))), VS[EK][EYE_MAX] __attribute__((aligned(128)));
	int16_t nb[EYE_MAX][9];		/* the nine patches around each one, or -1 */
	int8_t *A, *Q;			/* [EB][4096]; [EK][2 N][64] */
	uint8_t *K, *V;			/* [EK][T][64] */
	int32_t *X, *Z, *Tm;		/* [N][EH]; [N][EH]; [EB][5120] */
	int16_t *O, *M, *P;		/* [N][EH]; [N][EH]; [EB][4096] */
	int16_t *none;			/* a row of zeros */
	struct eye_mine { int32_t *S, *t; int16_t *a, *b, *c, *p; uint16_t *w; int8_t *hi, *lo, *woven; } u[2];
};
#define EPART(k) (e->h->at[k] < e->h->at[EYE_CUT] ? e->f + e->h->at[k] : e->f2 + (e->h->at[k] - e->h->at[EYE_CUT]))
#define EF(k) (e->h->f[k])
#define ONE (1.0f / 1048576.0f)

static size_t eye_lay(eye *e, uint8_t *b)
{
	size_t at = AL(sizeof *e);
#define LAY(p, n) { if (e) p = (void *)(b + at); at += AL(n); }
	LAY(e->A, EB * 4096) LAY(e->Q, EK * EYE_MAX * 2 * ED) LAY(e->K, EK * EYE_MAX * ED) LAY(e->V, EK * EYE_MAX * ED)
	LAY(e->X, EYE_MAX * EH * 4) LAY(e->Z, EYE_MAX * EH * 4) LAY(e->Tm, EB * 5120 * 4) LAY(e->O, EYE_MAX * EH * 2) LAY(e->M, EYE_MAX * EH * 2) LAY(e->P, EB * 4096 * 2) LAY(e->none, EH * 2)
	for (int u = 0; u < 2; u++) {
		LAY(e->u[u].S, EYE_MAX * 17 * 4) LAY(e->u[u].t, 4096 * 4) LAY(e->u[u].a, 4096 * 2) LAY(e->u[u].b, 4096 * 2) LAY(e->u[u].c, 4096 * 2) LAY(e->u[u].p, EYE_MAX * 2)
		LAY(e->u[u].w, EYE_MAX * 2) LAY(e->u[u].hi, 16 * EYE_MAX) LAY(e->u[u].lo, 16 * EYE_MAX) LAY(e->u[u].woven, EYE_MAX * 8)
	}
#undef LAY
	return at;
}
size_t eye_size(void) { return eye_lay(NULL, NULL); }
eye *eye_open(void *work, const void *file, const void *file2, int h, int w, int units)
{
	eye *e = work;
	eye_lay(e, work);
	e->h = file; e->f = file; e->f2 = file2 ? file2 : (const uint8_t *)file + e->h->at[EYE_CUT];
	e->k = units; e->H = h; e->W = w; e->N = h * w; e->T = (e->N + 31) & ~31;
	for (int i = 0; i < EH; i++) e->none[i] = 0;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
#define PLACE(y, x) ((((y) / 2) * (w / 2) + (x) / 2) * 4 + (y) % 2 * 2 + (x) % 2)
			for (int j = 0; j < 9; j++) {
				int v = y + j / 3 - 1, z = x + j % 3 - 1;
				e->nb[PLACE(y, x)][j] = v < 0 || z < 0 || v >= h || z >= w ? -1 : (int16_t)PLACE(v, z);
			}
		}
	return e;
}
/* rows of A times a matrix of 8-bit weights; `from`: the first output, a multiple of 32 */
static void eproduct(eye *e, int part, int all, int from, int N, int K, const int8_t *A, int rows, int stride, int u)
{
	const uint8_t *p = EPART(part);
	SYNC(e, u);
	DSTAGE(7)
	product8(A, rows, K, (const uint32_t *)p + from, (const int32_t *)p + all + from, (const int8_t *)p + all * 8 + (size_t)from * K, N, e->Tm, stride, from > 0, u, e->k);
	SYNC(e, u);
	DSTAGE(K == 1024 ? 0 : K == EI ? 1 : 2)
}
static void eadd(int32_t *X, const int16_t *y, int n, float unit)	/* X += y */
{
	int x;
	uint32_t m = split(unit * 1048576.0f, &x);
	int s = -(x + 1);
	if (s > 30) { m = s > 45 ? 0 : m >> (s - 30); s = 30; }
	accum_s32(X, y, n, (int)(m >> 1), s);
}
static void eresult(eye *e, int part, int b0, int rows, int stride, int u)	/* X += the product just made */
{
	struct eye_mine *z = e->u + u;
	for (int r = u; r < rows; r += e->k) eadd(e->X + (size_t)(b0 + r) * EH, z->a, EH, to16(e->Tm + (size_t)r * stride, z->a, EH, e->aunit[b0 + r] * EF(part)));
}
static void enormed(eye *e, int part, int b0, int rows, int u)
{
	struct eye_mine *z = e->u + u;
	for (int r = u; r < rows; r += e->k) {
		float f = rmsnorm(e->X + (size_t)(b0 + r) * EH, ONE, (const int16_t *)EPART(part), EF(part), 1e-5f, z->a, z->b, EH);
		e->aunit[b0 + r] = quant(z->b, e->A + (size_t)r * EH, EH, f, 0);
	}
}
#define BLOCKS(b0, n, all) for (int b0 = 0, n; n = (all) - b0 < EB ? (all) - b0 : EB, b0 < (all); b0 += EB)

static void econv(eye *e, int p, int u)
{
	struct eye_mine *z = e->u + u;
	float top = 1e-30f;
	BLOCKS(b0, n, e->N) {
		enormed(e, p, b0, n, u);
		eproduct(e, p + 1, 3 * EH, 0, 3 * EH, EH, e->A, n, 3 * EH, u);
		for (int r = u; r < n; r += e->k) {
			const int R = b0 + r; const int32_t *t = e->Tm + (size_t)r * 3 * EH; const float f = e->aunit[R] * EF(p + 1);
			const float g = to16(t, z->a, EH, f), v = to16(t + 2 * EH, z->b, EH, f);
			e->ounit[R][0] = to16(t + EH, e->O + (size_t)R * EH, EH, f);
			mulw_s16(z->a, z->b, e->Z + (size_t)R * EH, EH);
			e->zunit[R] = g * v; e->big[R] = (float)maxabs_s32(e->Z + (size_t)R * EH, EH) * g * v;
		}
	}
	SYNC(e, u);
	for (int r = 0; r < e->N; r++) top = e->big[r] > top ? e->big[r] : top;
	const float common = top * (1.0f / 32000.0f);		/* the filter adds up rows: they need one unit */
	for (int r = u; r < e->N; r += e->k) scale_by(e->Z + (size_t)r * EH, e->M + (size_t)r * EH, EH, e->zunit[r] * rcp(common));
	SYNC(e, u);
	BLOCKS(b0, n, e->N) {
		for (int r = u; r < n; r += e->k) {
			const int R = b0 + r; const int16_t *x[9];
			for (int j = 0; j < 9; j++) x[j] = e->nb[R][j] < 0 ? e->none : e->M + (size_t)e->nb[R][j] * EH;
			conv9_s16(x, (const int16_t *)EPART(p + 2), z->a, EH);
			mulw_s16(z->a, e->O + (size_t)R * EH, z->t, EH);
			float f = to16(z->t, z->b, EH, common * EF(p + 2) * 32768.0f * e->ounit[R][0]);
			e->aunit[R] = quant(z->b, e->A + (size_t)r * EH, EH, f, 0);
		}
		DSTAGE(3)
		eproduct(e, p + 4, EH, 0, EH, EH, e->A, n, EH, u);
		eresult(e, p + 4, b0, n, EH, u);
	}
}

/* one head: 64 numbers side by side with 64 zeros, since the operations take 128 */
static float ehead(eye *e, const int32_t *t, float unit, int norm, const int16_t *cs, struct eye_mine *z, int8_t *q, int32_t *sum)
{
	float f;
	for (int i = 0; i < ED; i++) z->t[i] = t[i], z->t[i + ED] = 0;
	if (norm) {
		f = rmsnorm(z->t, unit, (const int16_t *)z->c, EF(norm), 0.5e-5f, z->a, z->b, 128);	/* the mean over 128 is half that over 64 */
		for (int i = 0; i < 32; i++) z->a[i] = z->b[i] >> 1, z->a[i + 64] = z->b[i + 32] >> 1, z->a[i + 32] = z->a[i + 96] = 0;
		rope_s16(z->a, cs, z->b);
		for (int i = 0; i < 32; i++) z->a[i] = z->b[i], z->a[i + 32] = z->b[i + 64], z->a[i + 64] = z->a[i + 96] = 0;
		f *= 2.0f * 0.70710678f;
	} else
		f = to16(z->t, z->a, 128, unit);
	f = quant(z->a, (int8_t *)z->b, 128, f, sum);
	for (int i = 0; i < ED; i++) q[i] = ((int8_t *)z->b)[i];
	return f;
}
static void eattention(eye *e, int p, int u)
{
	struct eye_mine *z = e->u + u;
	const int N = e->N, T = e->T;
	const int16_t *pos = (const int16_t *)EPART(6), *qn = (const int16_t *)EPART(p + 2), *kn = (const int16_t *)EPART(p + 3), *expo = (const int16_t *)EPART(5);
	const float kunit = 8.0f * 32767.0f * EF(p + 3) * (1.0f / 127.0f / 65535.0f);
	int16_t cs[128] __attribute__((aligned(128)));
	int8_t q[ED];

	BLOCKS(b0, n, N) {
		enormed(e, p, b0, n, u);
		eproduct(e, p + 1, 2 * EH, 0, 2 * EH, EH, e->A, n, 2 * EH, u);
		for (int r = u; r < n; r += e->k) {
			const int R = b0 + r, y = R / 4 / (e->W / 2) * 2 + R % 4 / 2, x = R / 4 % (e->W / 2) * 2 + R % 2;
			const int32_t *t = e->Tm + (size_t)r * 2 * EH; const float f = e->aunit[R] * EF(p + 1);
			for (int i = 0; i < 16; i++) cs[i] = pos[y * 32 + i], cs[i + 16] = pos[x * 32 + i], cs[i + 64] = pos[y * 32 + 16 + i], cs[i + 80] = pos[x * 32 + 16 + i];
			for (int i = 32; i < 64; i++) cs[i] = cs[i + 64] = 0;
			for (int i = 0; i < ED; i++) z->c[i] = qn[i], z->c[i + ED] = 0;
			for (int h = 0; h < EQ; h++) e->qunit[R][h] = ehead(e, t + h * ED, f, p + 2, cs, z, e->Q + ((size_t)(h / 2) * EYE_MAX * 2 + R * 2 + h % 2) * ED, &e->qs[h / 2][R * 2 + h % 2]);
			for (int i = 0; i < ED; i++) z->c[i] = kn[i];
			for (int h = 0; h < EK; h++) {
				uint8_t *K = e->K + (size_t)h * EYE_MAX * ED + R / 32 * 2048 + R % 32 * 4, *V = e->V + (size_t)h * EYE_MAX * ED + R / 4 * 128 + R % 4;
				e->kx[R][h] = ehead(e, t + EH + h * ED, f, p + 3, cs, z, q, 0);
				for (int d = 0; d < ED; d++) K[d / 4 * 128 + d % 4] = (uint8_t)(q[d] + 128);
				e->vx[R][h] = ehead(e, t + EH + 512 + h * ED, f, 0, cs, z, q, 0);
				for (int d = 0; d < ED; d++) V[(size_t)(d / 32) * T * 32 + d % 32 * 4] = (uint8_t)(q[d] + 128);
			}
		}
		DSTAGE(6)
	}
	SYNC(e, u);
	float vtop = 1e-30f;
	for (int r = 0; r < N; r++) for (int h = 0; h < EK; h++) vtop = e->vx[r][h] > vtop ? e->vx[r][h] : vtop;
	const float vunit = vtop * (1.0f / 65535.0f), fk = rcp(kunit), fv = rcp(vunit);
	for (int r = u; r < T; r += e->k) for (int h = 0; h < EK; h++) {
		float a = r < N ? e->kx[r][h] * fk + 0.5f : 0, b = r < N ? e->vx[r][h] * fv + 0.5f : 0;
		e->KS[h][r] = a > 65535 ? 65535 : (uint16_t)a; e->VS[h][r] = b > 65535 ? 65535 : (uint16_t)b;
	}
	SYNC(e, u);
	for (int g = 0; g < EK; g++)
		for (int q0 = 16 * u; q0 < 2 * N; q0 += 16 * e->k) {	/* sixteen queries together, so that a block of keys or values serves them all */
			const int have = 2 * N - q0 < 16 ? 2 * N - q0 : 16;	/* a multiple of eight: patches come in fours */
			const uint8_t *V = e->V + (size_t)g * EYE_MAX * ED;
			uint32_t wsum[16];
			int32_t *to[16];
			for (int t = 0; t < T; t += 32) scores64(e->Q + ((size_t)g * EYE_MAX * 2 + q0) * ED, e->qs[g] + q0, have, e->K + (size_t)g * EYE_MAX * ED + t * ED, e->KS[g] + t, z->S + t * 16);
			for (int i = 0; i < have; i++) {
				const int R = (q0 + i) / 2, h = g * 2 + i % 2;
				int32_t *s = z->S + 16 * (size_t)T;
				int x, sh;
				uint32_t k, sum, mx, ws;
				float f;
				for (int t = 0; t < T; t += 32) COPY((uint8_t *)(s + t), (const uint8_t *)(z->S + t * 16 + i * 32), 128);
				for (int t = N; t < T; t++) s[t] = -(1 << 30);
				k = split(e->qunit[R][h] * kunit * (128.0f / 8.0f * 4096.0f), &x);
				sh = -x - 15;
				if (sh < 0) { sh = 0; k = 65535; }
				sum = softmax_s16(s, T, sh, k, expo, z->p);
				ws = weigh_s16(z->p, e->VS[g], z->w, T, &mx);
				f = 16383.0f * rcp((float)(mx ? mx : 1));
				if (f * (float)ws > 4194304.0f) f = 4194304.0f * rcp((float)ws);
				k = split(f, &x);
				wsum[i] = split_u14(z->w, T, k, -x, z->hi + (size_t)i * AL(T), z->lo + (size_t)i * AL(T));
				to[i] = e->Z + (size_t)R * EH + h * ED;
				e->ounit[R][h] = 32768.0f * vunit * rcp(f * (float)sum);
			}
			for (int i = 0; i < have; i++) for (int c = 0; c < ED; c++) to[i][c] = (int32_t)(-128 * wsum[i]);
			for (int i = 0; i < have; i += 4) {
				weave(z->hi + (size_t)i * AL(T), z->lo + (size_t)i * AL(T), AL(T), T, z->woven);
				for (int d = 0; d < ED; d += 32) {
					int32_t *const o[4] = { to[i] + d, to[i + 1] + d, to[i + 2] + d, to[i + 3] + d };
					values_four(z->woven, T, V + (size_t)d * T, o);
				}
			}
		}
	SYNC(e, u);
	DSTAGE(4)
	BLOCKS(b0, n, N) {
		for (int r = u; r < n; r += e->k) {
			const int R = b0 + r; const int32_t *o = e->Z + (size_t)R * EH;
			float big = 1e-30f;
			for (int h = 0; h < EQ; h += 2) {	/* two heads fill 128 places: the larger unit of the two bounds both */
				float a = e->ounit[R][h], b = e->ounit[R][h + 1], v = (float)maxabs_s32(o + h * ED, 128) * (a > b ? a : b);
				big = v > big ? v : big;
			}
			for (int h = 0; h < EQ; h++) {
				for (int i = 0; i < ED; i++) z->t[i] = o[h * ED + i], z->t[i + ED] = 0;
				scale_by(z->t, z->a, 128, e->ounit[R][h] * 32766.0f * rcp(big));
				for (int i = 0; i < ED; i++) z->b[h * ED + i] = z->a[i];
			}
			e->aunit[R] = quant(z->b, e->A + (size_t)r * EH, EH, big * (1.0f / 32766.0f), 0);
		}
		eproduct(e, p + 4, EH, 0, EH, EH, e->A, n, EH, u);
		eresult(e, p + 4, b0, n, EH, u);
	}
}

static void eforward(eye *e, int p, int u)
{
	struct eye_mine *z = e->u + u;
	const float up = EF(p + 8);
	BLOCKS(b0, n, e->N) {
		enormed(e, p + 5, b0, n, u);
		for (int c = 0; c < EI; c += 128) {
			eproduct(e, p + 6, 2 * EI, 2 * c, 256, EH, e->A, n, 256, u);
			for (int r = u; r < n; r += e->k) {
				const float f = e->aunit[b0 + r] * EF(p + 6); const int32_t *t = e->Tm + r * 256;
				scale_by(t, z->a, 128, f * 1024.0f);
				scale_by(t + 128, z->b, 128, f * rcp(up));
				swish_s16(z->a, 128, 1, (const int16_t *)EPART(3), z->c);
				mulr12_s16(z->c, z->b, e->P + (size_t)r * 4096 + c, 128);
			}
			DSTAGE(5)
		}
		SYNC(e, u);
		for (int r = u; r < n; r += e->k) e->aunit[b0 + r] = quant(e->P + (size_t)r * 4096, e->A + (size_t)r * EI, EI, 4.0f * up, 0);
		eproduct(e, p + 7, EH, 0, EH, EI, e->A, n, EH, u);
		eresult(e, p + 7, b0, n, EH, u);
	}
}

static inline int32_t times(int32_t x, int32_t m, int s) { return (int32_t)(((int64_t)x * m) >> s); }
void eye_look(eye *e, const int8_t *px, int32_t *rows, int u)
{
	struct eye_mine *z = e->u + u;
	const int N = e->N, tail = 7 + EYE_L * 9;
	int x;
	uint32_t m;
	DSTART
	/* the patches: 768 numbers -> 1024, normed */
	m = split(EF(0) * 1048576.0f, &x);
	BLOCKS(b0, n, N) {
		const int32_t *bias = (const int32_t *)EPART(1);
		eproduct(e, 0, EH, 0, EH, 768, px + (size_t)b0 * 768, n, EH, u);
		for (int r = u; r < n; r += e->k) {
			int32_t *X = e->X + (size_t)(b0 + r) * EH; const int32_t *t = e->Tm + (size_t)r * EH;
			for (int i = 0; i < EH; i++) z->t[i] = times(t[i], (int32_t)m, -x) + bias[i];
			float f = rmsnorm(z->t, ONE, (const int16_t *)EPART(2), EF(2), 1e-5f, z->a, z->b, EH);
			for (int i = 0; i < EH; i++) X[i] = 0;
			eadd(X, z->b, EH, f);
		}
	}
	SYNC(e, u);
	for (int l = 0; l < EYE_L; l++) {
		if (e->h->conv >> l & 1) { econv(e, 7 + l * 9, u); SYNC(e, u); } else { eattention(e, 7 + l * 9, u); SYNC(e, u); }
#ifdef EYEDUMP
		fwrite(e->X, 4 * EH, N, eyedump);
#endif
		eforward(e, 7 + l * 9, u);
		SYNC(e, u);
#ifdef EYEDUMP
		fwrite(e->X, 4 * EH, N, eyedump);
#endif
	}
	/* four patches -> one row of the language model */
	BLOCKS(b0, n, N / 4) {
		const int16_t *lb = (const int16_t *)EPART(tail + 1); const int32_t *b1 = (const int32_t *)EPART(tail + 3), *b2 = (const int32_t *)EPART(tail + 5);
		for (int r = u; r < n; r += e->k) {
			float f[4], U = EF(tail + 1);
			for (int q = 0; q < 4; q++) {
				const int32_t *X = e->X + (size_t)((b0 + r) * 4 + q) * EH; int64_t s = 0;
				for (int i = 0; i < EH; i++) s += X[i];
				for (int i = 0; i < EH; i++) z->t[i] = X[i] - (int32_t)(s >> 10);
				f[q] = rmsnorm(z->t, ONE, (const int16_t *)EPART(tail), EF(tail), 1e-6f, z->a, z->b + q * EH, EH);
				U = f[q] > U ? f[q] : U;
			}
			for (int q = 0; q < 4; q++) {
				const int32_t a = (int32_t)(f[q] * rcp(U) * 16383.0f), b = (int32_t)(EF(tail + 1) * rcp(U) * 16383.0f);
				for (int i = 0; i < EH; i++) z->c[q * EH + i] = (int16_t)((z->b[q * EH + i] * a + lb[i] * b + 16384) >> 15);
			}
			e->aunit[b0 + r] = quant(z->c, e->A + (size_t)r * 4096, 4096, U * (32768.0f / 16383.0f), 0);
		}
		eproduct(e, tail + 2, 4096, 0, 4096, 4096, e->A, n, 4096, u);
		for (int r = u; r < n; r += e->k) {
			scale_by(e->Tm + (size_t)r * 4096, z->a, 4096, e->aunit[b0 + r] * EF(tail + 2) * 1024.0f);
			for (int i = 0; i < 4096; i++) { int v = z->a[i] + b1[i]; z->a[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
			swish_s16(z->a, 4096, 1, (const int16_t *)EPART(4), z->b);
			e->aunit[b0 + r] = quant(z->b, e->A + (size_t)r * 4096, 4096, 1.0f / 1024.0f, 0);
		}
		eproduct(e, tail + 4, 2048, 0, 2048, 4096, e->A, n, 2048, u);
		for (int r = u; r < n; r += e->k) {
			const int32_t *t = e->Tm + (size_t)r * 2048;
			m = split(e->aunit[b0 + r] * EF(tail + 4) * 1048576.0f, &x);
			for (int i = 0; i < 2048; i++) rows[(size_t)(b0 + r) * 2048 + i] = times(t[i], (int32_t)m, -x) + b2[i];
		}
		SYNC(e, u);
	}
}
