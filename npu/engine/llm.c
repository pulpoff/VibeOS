/* SPDX-License-Identifier: GPL-3.0-or-later */
/* llm.c: LFM3-1.7B forward pass.  Between the big products every row carries 16-bit numbers and one float: its unit. */
#include "llm.h"
#include "ops.h"

struct llm_count llm_count;
#ifdef STAGES
extern unsigned long long HAP_perf_get_pcycles(void);
static uint64_t stage_t[8], stage_0;
#define STAGE(k) if (!u) { uint64_t z = HAP_perf_get_pcycles(); stage_t[k] += z - stage_0; stage_0 = z; }
static volatile uint64_t astage_t[4]; static uint64_t astage_0;
#define ASTART if (!u) astage_0 = HAP_perf_get_pcycles();
#define ASTAGE(k) if (!u) { uint64_t z = HAP_perf_get_pcycles(); astage_t[k] += z - astage_0; astage_0 = z; }
#else
#define STAGE(k)
#define ASTART
#define ASTAGE(k)
#endif

enum { MANY = 16, NEARBY = 512 };		/* queries whose weights wait for the values */
struct mem {			/* everything lives in the work buffer, 128-byte aligned */
	int32_t X[ROWS][H];		/* residual stream, Q20 */
	int32_t T[ROWS][3 * H];		/* output of a big product */
	struct scratch { int32_t Z[H]; int16_t Y[H], Bv[H], Cv[H], Xv[H]; } u[2];	/* one for each vector unit */
	int16_t P[ROWS][I];
	int8_t A[ROWS * I];		/* 8-bit rows, packed without gaps */
	int8_t A8[ROWS * I];		/* ... eight rows interleaved */
	int32_t G[ROWS * I / 32];
	int32_t TG[ROWS][256];
	int8_t Q[NK][ROWS * 4][HD];
	int32_t QS[NK][ROWS * 4];
	int16_t cs[2][ROWS][HD];	/* position rows of both kinds of attention */
	int32_t O[ROWS][NQ][HD];
	int16_t conv[NCONV][ROWS][H];	/* gated inputs of the rows not yet kept */
	int16_t hist[NCONV][6][H];	/* ... of the last six kept tokens */
	int32_t val[ROWS][TOPK];
};
struct llm {
	struct weights f;
	const uint8_t *signs;		/* the one-bit first look, or none */
	const int32_t *seen;		/* a picture's rows [][H], 2^20 is one: a token t < 0 is row -1 - t */
	int32_t *tap;			/* [rows][5][H] residuals behind layers 2, 6, 10, 18, 22, for the drafter; or none */
	float tapc[5];
	const struct file_head *h;
	struct mem *m;
	int ctx, pos, n;
	int8_t parent[ROWS], depth[ROWS];
	uint32_t anc[ROWS];
	int32_t slotpos[RING];		/* position held by each slot of the sliding layers, -1 none */
	float cunit[NCONV][ROWS], hunit[NCONV][6];
	float aunit[ROWS], ounit[ROWS][NQ], qunit[ROWS][NQ];
	int32_t id[ROWS][TOPK], fine[ROWS][TOPK], best[ROWS];
	uint8_t *K[NATT], *V[NATT];	/* caches: [head][slots rounded to 32][128] */
	uint16_t *KS[NATT], *VS[NATT];	/* their scales [head][slots] */
	int slots[NATT];
	struct wide { int32_t *S; int16_t *p; uint16_t *w; int8_t *hi, *lo, *woven; } u[2];	/* attention scores of 8 rows, weights of MANY */
	int units, k;			/* vector units there are; at work in this pass */
};

static inline const uint8_t *at(const llm *m, uint64_t off)
{
	int i = m->f.n - 1;
	while (m->f.from[i] > off)
		i--;
	return m->f.p[i] + ((uint32_t)off - m->f.from[i]);
}

int llm_cut(const struct file_head *h, uint32_t from[PIECES + 1])
{
	int n = 0;
	for (int l = 0; l < L; l += 4)
		from[n++] = l ? (uint32_t)h->layer[l].norm1 : 0;
	from[n++] = (uint32_t)h->fnorm;
	from[n++] = (uint32_t)(h->head + (uint64_t)(h->panels / 2 & ~7u) * (128 * (1 + 2048 / 128 + 2048 / 8)));	/* every piece under 128 MB: larger ones take twice the room in the DSP's address window */
	from[n++] = (uint32_t)h->lo;
	from[n] = (uint32_t)h->tok;
	return n;
}

static void copy(uint8_t *to, const uint8_t *from, size_t n)
{
	while (n--)
		*to++ = *from++;
}
#ifndef COPY
#define COPY copy
#endif

/* Two vector units run the same program: every loop over rows takes its share (row r belongs to unit r % k), and SYNC
 * waits until both have come as far.  One unit: SYNC is nothing. */
#ifndef NULL
#define NULL ((void *)0)
#endif
#ifndef SYNC
#define SYNC(m, u) ((void)(u))
#define SYNC_ALL(m, u) ((void)(u))
#define SOON(p, n)
#endif
#ifndef HOLD
#define HOLD(m, u, p, n) (p)	/* on the DSP: a copy in its own memory, made and read by both units */
#endif
#ifndef NEAR
#define NEAR(p, n) ;
#endif
#define MY_ROWS(r, m, u) for (int r = (u); r < (m)->n; r += (m)->k)

#define AL(x) (((x) + 127) & ~(size_t)127)
static size_t slots_of(int type, int ctx) { return type == 's' ? RING : ((size_t)ctx + ROWS + NEARBY - 1) / NEARBY * NEARBY; }
/* A head's values lie in the order they are read: NEARBY tokens at a time (a ring as a whole), of these the four quarters of the 128 dimensions,
 * of these four tokens in 128 bytes.  Quarter by quarter for all tokens, they lay 257 KB apart, on the same places of the cache. */
static inline int near_of(int N) { return N == RING ? RING : NEARBY; }
static inline size_t vplace(int N, int s, int i) { const int C = near_of(N); return (size_t)(s / C) * C * HD + (size_t)(i / 32) * C * 32 + s % C / 4 * 128 + i % 32 * 4 + s % 4; }

size_t llm_size(int ctx)
{
	size_t T = slots_of('f', ctx), n = AL(sizeof(struct llm)) + AL(sizeof(struct mem)) + 2 * (AL(T * (MANY + 1) * 4) + 2 * AL(T * 2) + 2 * MANY * AL(T) + NEARBY * 8);
	for (int l = 0, f = 6; l < NATT; l++, f--)
		n += (f > 0 ? T : RING) * (2 * NK * HD + 2 * NK * 2) + 4 * 128;
	return n;
}

llm *llm_attach(void *work, const struct weights *w, int ctx)
{
	uint8_t *b = work;
	llm *m = work;
	size_t T = slots_of('f', ctx);
	const struct file_head *h = (const void *)w->p[0];

	b += AL(sizeof *m);
	m->f = *w; m->h = h; m->ctx = ctx;
	m->m = (struct mem *)b; b += AL(sizeof(struct mem));
	for (int u = 0; u < 2; u++) {
		m->u[u].S = (int32_t *)b; b += AL(T * (MANY + 1) * 4);
		m->u[u].p = (int16_t *)b; b += AL(T * 2);
		m->u[u].w = (uint16_t *)b; b += AL(T * 2);
		m->u[u].hi = (int8_t *)b; b += MANY * AL(T);
		m->u[u].lo = (int8_t *)b; b += MANY * AL(T);
		m->u[u].woven = (int8_t *)b; b += NEARBY * 8;
	}
	m->units = 1;
	m->signs = NULL;
	m->seen = NULL;
	m->tap = NULL;
	for (int l = 0, a = 0; l < L; l++)
		if (h->layer[l].type != 'c') {
			size_t s = slots_of(h->layer[l].type, ctx);
			m->slots[a] = s;
			m->K[a] = b; b += s * NK * HD;
			m->V[a] = b; b += s * NK * HD;
			m->KS[a] = (uint16_t *)b; b += AL(s * NK * 2);
			m->VS[a++] = (uint16_t *)b; b += AL(s * NK * 2);
		}
	return m;
}

llm *llm_init(void *work, const struct weights *w, int ctx)
{
	llm *m = llm_attach(work, w, ctx);
	for (uint8_t *z = (uint8_t *)m->K[0], *e = (uint8_t *)work + llm_size(ctx); z < e; z++)
		*z = 128;
	llm_rewind(m);
	return m;
}

/* what a kept text consists of: the last six gated inputs of the convolutions, the ring of the sliding layers, and of
 * the global layers the slots used so far.  One walk for size, save and load */
static size_t walk(llm *m, uint8_t *b, int how)		/* 0 size, 1 save, 2 load */
{
	size_t at = 0;
#define PART(p, n) { size_t k = (n); if (how == 1) COPY(b + at, (const uint8_t *)(p), k); else if (how == 2) COPY((uint8_t *)(p), b + at, k); at += AL(k); }
	int32_t head[128 / 4] = { m->pos };
	PART(head, 128)
	if (how == 2)
		m->pos = head[0];
	PART(m->slotpos, sizeof m->slotpos)
	PART(m->hunit, sizeof m->hunit)
	PART(m->m->hist, sizeof m->m->hist)
	for (int a = 0; a < NATT; a++) {
		const int N = m->slots[a], used = N == RING ? RING : (m->pos + 31) & ~31;
		for (int h = 0; h < NK; h++) {
			PART(m->K[a] + (size_t)h * N * HD, (size_t)used * HD)
			PART(m->V[a] + (size_t)h * N * HD, (size_t)(used + near_of(N) - 1) / near_of(N) * near_of(N) * HD)
			PART(m->KS[a] + h * N, (size_t)used * 2)
			PART(m->VS[a] + h * N, (size_t)used * 2)
		}
	}
#undef PART
	return at;
}
size_t llm_state(const llm *m) { return walk((llm *)m, 0, 0); }
void llm_save(const llm *m, void *to) { walk((llm *)m, to, 1); }
void llm_load(llm *m, const void *from) { walk(m, (uint8_t *)from, 2); }

void llm_units(llm *m, int n) { m->units = n; }
void llm_signs(llm *m, const void *s) { m->signs = s; }
void llm_seen(llm *m, const int32_t *rows) { m->seen = rows; }
void llm_taps(llm *m, int32_t *t, const float c[5]) { m->tap = t; for (int i = 0; i < 5; i++) m->tapc[i] = c[i]; }
int llm_pos(const llm *m) { return m->pos; }
const uint32_t *volatile llm_not;	/* a bit for each token that is not to be written now; NULL: all may */
int llm_best(const llm *m, int row)	/* of the few that were looked at closely: when none of them may be written, the best is */
{
	const uint32_t *not = llm_not;
	int best = m->best[row], first = 1;
	int32_t top = 0;
	if (!not || !(not[best >> 5] >> (best & 31) & 1))
		return best;
	for (int k = 0; k < TOPK; k++) {
		const int t = m->id[row][k];
		if (t < 0 || (not[t >> 5] >> (t & 31) & 1) || (!first && m->fine[row][k] <= top))
			continue;
		best = t; top = m->fine[row][k]; first = 0;
	}
	return best;
}

/* the n-th best token, 0 the best, of those with a bit in `may` (NULL: all); -1: there are not so many.  llm_lead: by how much it is behind the best of all */
int llm_nth(const llm *m, int row, int n, const uint32_t *may)
{
	int32_t last = INT32_MAX, top = INT32_MIN;
	int t = -1;
	for (int k = 0; k < TOPK; k++)
		if (m->fine[row][k] > top)
			top = m->fine[row][k];
	for (int i = 0; i <= n; i++) {
		int best = -1;
		for (int k = 0; k < TOPK; k++)
			if (m->fine[row][k] < last && (!may || (may[m->id[row][k] >> 5] >> (m->id[row][k] & 31) & 1)) && (best < 0 || m->fine[row][k] > m->fine[row][best]))
				best = k;
		if (best < 0)
			return -1;
		last = m->fine[row][best]; t = m->id[row][best];
	}
	extern float llm_lead;
	llm_lead = (float)(last - top) * m->aunit[row] * m->h->fhead;
	return t;
}
float llm_lead;			/* by how much `tok` led, or -99 */
/* the best token, but `tok` only when it leads the next best by more than `bar` (natural units) */
int llm_best_unless(const llm *m, int row, int tok, float bar)
{
	int second = -1;
	int32_t lead = 0;
	llm_lead = -99;
	if (bar < -500)		/* whatever the others are */
		return tok;
	if (m->best[row] != tok) {	/* not the best: by how much behind?  A bar below 0 takes it all the same */
		int32_t top = 0;
		int there = 0;
		for (int k = 0; k < TOPK; k++) {
			if (m->id[row][k] == tok) { lead = m->fine[row][k]; there = 1; }
			if (m->id[row][k] == m->best[row]) top = m->fine[row][k];
		}
		if (there)
			llm_lead = (float)(lead - top) * m->aunit[row] * m->h->fhead;
		return there && llm_lead > bar ? tok : llm_best(m, row);
	}
	for (int k = 0; k < TOPK; k++)
		if (m->id[row][k] == tok)
			lead = m->fine[row][k];
		else if (second < 0 || m->fine[row][k] > m->fine[row][second])
			second = k;
	llm_lead = (float)(lead - m->fine[row][second]) * m->aunit[row] * m->h->fhead;
	return llm_lead > bar ? tok : m->id[row][second];
}

void llm_rewind(llm *m)
{
	m->pos = m->n = 0;
	for (int i = 0; i < RING; i++)
		m->slotpos[i] = -1;
	for (int c = 0; c < NCONV; c++)
		for (int j = 0; j < 6; j++) {
			m->hunit[c][j] = 0;
			for (int i = 0; i < H; i++)
				m->m->hist[c][j][i] = 0;
		}
}

/* f = m * 2^e with 2^15 <= m < 2^16 */
static uint32_t split(float f, int *e)
{
	union { float f; uint32_t u; } v = { f };
	uint32_t m;
	if (f <= 0) { *e = -60; return 32768; }
	m = (((v.u & 0x7fffff) | 0x800000) + 128) >> 8;
	*e = (int)(v.u >> 23) - 127 - 15;
	if (m == 65536) { m = 32768; ++*e; }
	return m;
}

static void scale_by(const int32_t *x, int16_t *y, int n, float f)	/* y = x * f */
{
	int e;
	uint32_t m = split(f, &e);
	e += 30;
	scale_s32_s16(x, y, n, e < -31 ? -31 : e > 30 ? 30 : e, m);
}

/* 16-bit row -> 8 bits, using the whole range; returns the unit of the 8-bit numbers */
static float quant(const int16_t *x, int8_t *a, int n, float unit, int32_t *sum)
{
	int mx = maxabs_s16(x, n), R, t = split15(127.0f * rcp((float)(mx < 256 ? 256 : mx)), &R);
	int32_t s = quant_s16_s8(x, n, R, t - 15, a);
	if (sum)
		*sum = s;
	return unit * (float)(1 << t) * rcp((float)R);
}

/* y = g * x / rms(x); returns the unit of y */
static float rmsnorm(const int32_t *x, float unit, const int16_t *g, float fg, float eps, int16_t *t, int16_t *y, int n)
{
	uint32_t mx = maxabs_s32(x, n);
	float f, var;
	if (!mx) {
		for (int i = 0; i < n; i++)
			y[i] = 0;
		return 1;
	}
	f = 32766.0f * rcp((float)mx);
	scale_by(x, t, n, f);
	unit *= rcp(f);
	var = ((float)sumsq_s16(t, n) + 0.5f * (float)n) * 1024.0f * f_of((uint32_t)(127 - __builtin_ctz(n)) << 23) * unit * unit;
	mulq15_s16(t, g, y, n);
	return unit * 32768.0f * fg * rsqrt(var + eps);
}

static void pack_rows(llm *m, int first, int rows, int K, int u)	/* the rows a product reads: interleaved, with their group sums */
{
	struct mem *b = m->m;
	SYNC(m, u);
	for (int r = u; r < rows; r += m->k)
		group_sums(b->A + (size_t)(first + r) * K, K, b->G + (size_t)r * K / 32);
	for (int i = 8 * u; i < rows; i += 8 * m->k)
		pack8(b->A + (size_t)(first + i) * K, K, rows - i < 8 ? rows - i : 8, K, b->A8 + (size_t)i * K);
	SYNC(m, u);
}

static void product(llm *m, uint64_t off, int N, int K, int rows, int32_t *out, int stride, int u)
{
	STAGE(7)
	pack_rows(m, 0, rows, K, u);
	STAGE(0)
	panels_q4(m->m->A8, m->m->G, rows, K, at(m, off), N, out, stride, u, m->k);
	SYNC(m, u);
	STAGE(K > 2048 ? 2 : 1)
	if (!u) {
		llm_count.weight_bytes += (uint64_t)(N / 32) * PANEL_BYTES(K);
		llm_count.macs += (uint64_t)N * K * rows;
	}
}

static void add_normed(llm *m, int r, uint64_t norm, float fnorm, float unit, int u)	/* X += norm(T) */
{
	struct mem *b = m->m;
	struct scratch *z = b->u + u;
	float f = rmsnorm(b->T[r], unit, (const int16_t *)(at(m, norm)), fnorm, m->h->eps, z->Xv, z->Y, H) * 1048576.0f;
	int e;
	uint32_t k = split(f, &e);
	accum_s32(b->X[r], z->Y, H, (int)(k >> 1), -(e + 1));
}

static void normed_input(llm *m, uint64_t norm, float fnorm, int u)	/* A = 8-bit norm(X) */
{
	struct mem *b = m->m;
	struct scratch *z = b->u + u;
	MY_ROWS(r, m, u) {
		float f = rmsnorm(b->X[r], 1 / 1048576.0f, (const int16_t *)(at(m, norm)), fnorm, m->h->eps, z->Xv, z->Y, H);
		m->aunit[r] = quant(z->Y, b->A + r * H, H, f, 0);
	}
}

static void scale_s16_part(const int32_t *x, int16_t *y, float f)	/* 32 numbers */
{
	int e;
	uint32_t m = split(f, &e);
	e += 30;
	scale32(x, y, e < -31 ? -31 : e > 30 ? 30 : e, m);
}

static float to16(const int32_t *x, int16_t *y, int n, float unit)	/* 32 -> 16 bits, whole range */
{
	uint32_t mx = maxabs_s32(x, n);
	float f = mx ? 32766.0f * rcp((float)mx) : 1;
	scale_by(x, y, n, f);
	return unit * rcp(f);
}

/* last: the final layer of words whose successors are known already: only what later words look back at is worked out */
static void convolution(llm *m, const struct layer_file *l, int c, int last, int u)
{
	struct mem *b = m->m;
	struct scratch *z = b->u + u;
	const int16_t *w = (const int16_t *)(at(m, l->aux));

	if (last) {				/* the middle third is the gate behind the filter */
		product(m, l->m1, H, H, m->n, b->T[0], 3 * H, u);
		product(m, l->m1 + 2 * (H / 32) * PANEL_BYTES(H), H, H, m->n, b->T[0] + 2 * H, 3 * H, u);
	} else
		product(m, l->m1, 3 * H, H, m->n, b->T[0], 3 * H, u);
	MY_ROWS(r, m, u) {	/* gated input: first part times third part */
		float f = m->aunit[r] * l->fm1, ub = to16(b->T[r], z->Bv, H, f), ux = to16(b->T[r] + 2 * H, z->Xv, H, f);
		mulq15_s16(z->Bv, z->Xv, b->conv[c][r], H);
		m->cunit[c][r] = ub * ux * 32768.0f;
	}
	SYNC(m, u);
	if (last)
		return;
	MY_ROWS(r, m, u) {
		const int16_t *g[7];
		float s[7], mx = 0, f;
		uint16_t k[7];
		for (int j = 6, a = r; j >= 0; j--)
			if (a >= 0) {
				g[j] = b->conv[c][a]; s[j] = m->cunit[c][a];
				a = m->parent[a];
			} else {
				g[j] = b->hist[c][6 + a]; s[j] = m->hunit[c][6 + a];
				a--;
			}
		for (int j = 0; j < 7; j++)
			mx = s[j] > mx ? s[j] : mx;
		for (int j = 0; j < 7; j++)
			k[j] = (uint16_t)(65535.0f * s[j] * rcp(mx) + 0.5f);
		fir_s16(g, w, k, z->Z, H);
		f = to16(z->Z, z->Bv, H, mx * l->ffir * (65536.0f / 65535.0f));
		f *= to16(b->T[r] + H, z->Cv, H, m->aunit[r] * l->fm1);
		mulw_s16(z->Bv, z->Cv, z->Z, H);
		f = to16(z->Z, z->Y, H, f);
		m->ounit[r][0] = quant(z->Y, b->A + r * H, H, f, 0);
	}
	MY_ROWS(r, m, u)
		m->aunit[r] = m->ounit[r][0];
	product(m, l->m2, H, H, m->n, b->T[0], 3 * H, u);
}

static float sigmoid(const llm *m, float x)	/* the gates: 16 numbers per row */
{
	x *= 2048.0f;
	return (float)lut((const int16_t *)(at(m, m->h->sigm)), (int16_t)(x < -32768.0f ? -32768 : x > 32767.0f ? 32767 : (int)x)) * (1.0f / 32768.0f);
}

static int slot(int type, int pos) { return type == 's' ? pos % RING : pos; }

static void attention(llm *m, const struct layer_file *l, int a, int u)
{
	struct mem *b = m->m;
	struct scratch *z = b->u + u;
	const struct wide *W = m->u + u;
	const int16_t *qn = (const int16_t *)(at(m, l->aux)), *kn = qn + HD, *expo = (const int16_t *)(at(m, m->h->expo));
	const int type = l->type, slots = m->slots[a], C = near_of(slots), T = type == 's' ? RING : (m->pos + m->n + 31) & ~31;
	const float kunit = l->fk * (11.3137085f * 32768.0f / 127.0f / 65535.0f);	/* a normed key's norm is at most sqrt(128) max(g) */

	product(m, l->m1, KQVG, H, m->n, b->T[0], 3 * H, u);
	MY_ROWS(r, m, u) {
		const int16_t *cs = b->cs[type == 's'][r];
		const int s = slot(type, m->pos + r);
		float f = m->aunit[r] * l->fm1, v;
		for (int h = 0; h < NQ + NK; h++) {
			int8_t *q = h < NQ ? b->Q[h / 4][r * 4 + h % 4] : (int8_t *)z->Z;
			int32_t *t = b->T[r] + h * HD;
			v = rmsnorm(t, f, h < NQ ? qn : kn, h < NQ ? l->fq : l->fk, m->h->eps, z->Xv, z->Y, HD);
			for (int i = 0; i < HD; i++)		/* room for the rotation: 15 bits */
				z->Bv[i] = z->Y[i] >> 1;
			rope_s16(z->Bv, cs, z->Cv);
			v = quant(z->Cv, q, HD, 2 * v, h < NQ ? &b->QS[h / 4][r * 4 + h % 4] : 0);
			if (h < NQ) {
				m->qunit[r][h] = v;
			} else {
				uint8_t *k = m->K[a] + (size_t)(h - NQ) * slots * HD + s / 32 * 32 * HD + s % 32 * 4;
				float x = v * rcp(kunit) + 0.5f;
				for (int i = 0; i < HD; i++)
					k[i / 4 * 128 + i % 4] = (uint8_t)(q[i] + 128);
				m->KS[a][(h - NQ) * slots + s] = x > 65535 ? 65535 : (uint16_t)x;
			}
		}
		for (int h = 0; h < NK; h++) {
			int8_t *q = (int8_t *)z->Z;
			uint8_t *k = m->V[a] + (size_t)h * slots * HD;
			float x = quant(z->Cv, q, HD, to16(b->T[r] + (NQ + NK + h) * HD, z->Cv, HD, f), 0);
			for (int i = 0; i < HD; i++)
				k[vplace(slots, s, i)] = (uint8_t)(q[i] + 128);
			x = x * rcp(l->vunit) + 0.5f;
			m->VS[a][h * slots + s] = x > 65535 ? 65535 : (uint16_t)x;
		}
	}
	SYNC(m, u);
	STAGE(2)
	/* Both units work on the same head group at the same time, each on MANY queries of its own.  A block of keys is read from memory once and
	 * used by all of them, so is a block of values; four queries go through the values together, so that their weights stay in the first-level cache. */
	for (int g = 0; g < NK; g++) {
		const uint8_t *kg = m->K[a] + (size_t)g * slots * HD, *vg = m->V[a] + (size_t)g * slots * HD;
		const int mine = 8 * m->k;		/* from one eight of my queries to the next */
		SYNC(m, u);
		for (int round = 0; round < m->n * 4; round += mine * (MANY / 8)) {	/* a unit without queries takes part all the same: the blocks are copied together */
			const int r1 = round + 8 * u;
			uint32_t wsum[MANY];
			int32_t *to[MANY];
			int have = 0;
			ASTART
			NEAR(kg, (size_t)(T < C ? T : C) * HD)
			for (int t0 = 0; t0 < T; t0 += C) {
				const int n = T - t0 < C ? T - t0 : C;
				const uint8_t *k = HOLD(m, u, kg + (size_t)t0 * HD, (size_t)n * HD);
				if (t0 + n < T)
					NEAR(kg + (size_t)(t0 + n) * HD, (size_t)(T - t0 - n < C ? T - t0 - n : C) * HD)
				for (int e = 0, r0 = r1; e < MANY / 8 && r0 < m->n * 4; e++, r0 += mine)
					for (int t = 0; t < n; t += 32)
						scores_block(b->Q[g][r0], b->QS[g] + r0, m->n * 4 - r0 < 8 ? m->n * 4 - r0 : 8, k + (size_t)t * HD, m->KS[a] + g * slots + t0 + t, W->S + ((size_t)e * T + t0 + t) * 8);
			}
			ASTAGE(0)
			for (int e = 0, r0 = r1; e < MANY / 8 && r0 < m->n * 4; e++, r0 += mine)
				for (int i = 0; i < 8 && r0 + i < m->n * 4; i++, have++) {
					const int r = (r0 + i) / 4, h = g * 4 + i % 4, p = m->pos + m->depth[r];
					const int32_t *S = W->S + (size_t)e * T * 8;
					int32_t *s = W->S + MANY * (size_t)T;		/* one row, gathered behind the blocks */
					int ex, sh;
					uint32_t k, sum, mx, ws;
					float f;
					for (int t = 0; t < T; t += 32)
						COPY((uint8_t *)(s + t), (const uint8_t *)(S + t * 8 + i * 32), 128);
					if (type == 's') {		/* only tokens at most 255 back */
						for (int t = 0; t < T; t++)
							if (m->slotpos[t] < 0 || m->slotpos[t] <= p - WIN)
								s[t] = -(1 << 30);
					} else
						for (int t = m->pos; t < T; t++)
							s[t] = -(1 << 30);
					for (int j = 0; j <= r; j++)
						if (m->anc[r] >> j & 1) {
							int t = slot(type, m->pos + j);
							s[t] = S[t / 32 * 32 * 8 + i * 32 + t % 32];
						}
					k = split(m->qunit[r][h] * kunit * (128.0f / 11.3137085f * 4096.0f), &ex);	/* to Q12 */
					sh = -ex - 15;
					if (sh < 0) { sh = 0; k = 65535; }
					sum = softmax_s16(s, T, sh, k, expo, W->p);
					ASTAGE(1)
					ws = weigh_s16(W->p, m->VS[a] + g * slots, W->w, T, &mx);
					f = 16383.0f * rcp((float)(mx ? mx : 1));
					if (f * (float)ws > 4194304.0f)
						f = 4194304.0f * rcp((float)ws);
					k = split(f, &ex);
					wsum[have] = split_u14(W->w, T, k, -ex, W->hi + have * AL(T), W->lo + have * AL(T));
					to[have] = b->O[r][h];
					m->ounit[r][h] = 32768.0f * l->vunit * rcp(f * (float)sum)
						* sigmoid(m, (float)b->T[r][(NQ + 2 * NK) * HD + h] * m->aunit[r] * l->fm1);
					ASTAGE(2)
				}
			for (int q = 0; q < have; q++)
				for (int c = 0; c < HD; c++)
					to[q][c] = (int32_t)(-128 * wsum[q]);
			NEAR(vg, (size_t)C * HD)
			for (int t = 0; t < T; t += C) {
				const int n = T - t < C ? T - t : C;
				const uint8_t *v = HOLD(m, u, vg + (size_t)t * HD, (size_t)C * HD);
				if (t + C < T)
					NEAR(vg + (size_t)(t + C) * HD, (size_t)C * HD)
				for (int q = 0; q < have; q += 4) {
					weave(W->hi + q * AL(T) + t, W->lo + q * AL(T) + t, AL(T), n, W->woven);
					for (int d = 0; d < HD; d += 32) {
						int32_t *const o[4] = { to[q] + d, to[q + 1] + d, to[q + 2] + d, to[q + 3] + d };
						values_four(W->woven, n, v + (size_t)d * C, o);
					}
				}
			}
			ASTAGE(3)
		}
	}
	SYNC(m, u);
	STAGE(3)
	MY_ROWS(r, m, u) {		/* all heads to one unit, then 8 bits */
		float big = 1e-30f;
		for (int h = 0; h < NQ; h++) {
			float v = (float)maxabs_s32(b->O[r][h], HD) * m->ounit[r][h];
			big = v > big ? v : big;
		}
		for (int h = 0; h < NQ; h++)
			scale_by(b->O[r][h], z->Y + h * HD, HD, m->ounit[r][h] * 32766.0f * rcp(big));
		m->aunit[r] = quant(z->Y, b->A + r * H, H, big * (1.0f / 32766.0f), 0);
	}
	product(m, l->m2, H, H, m->n, b->T[0], 3 * H, u);
}

static void feed_forward(llm *m, const struct layer_file *l, int u)
{
	struct mem *b = m->m;
	const int16_t *sig = (const int16_t *)(at(m, m->h->sigm));
	const uint8_t *p = at(m, l->w13);

	STAGE(7)
	normed_input(m, l->norm3, l->fnorm3, u);
	pack_rows(m, 0, m->n, H, u);
	for (int c = 0; c < I; c += 128) {	/* four panels of the gate and four of the up-projection take turns in the file */
		panels_q4(b->A8, b->G, m->n, H, p + 2 * c / 32 * PANEL_BYTES(H), 256, b->TG[0], 256, u, m->k);
		SYNC(m, u);
		MY_ROWS(r, m, u) {
			float f = m->aunit[r] * l->fw13;
			int32_t *t = b->TG[r];
			struct scratch *z = b->u + u;
			for (int j = 0; j < 4; j++) {
				scale_s16_part(t + 64 * j, z->Bv + 32 * j, f * 1024.0f);
				scale_s16_part(t + 64 * j + 32, z->Cv + 32 * j, f * rcp(l->uunit));
			}
			swish_s16(z->Bv, 128, 1, sig, z->Xv);
			mulr12_s16(z->Xv, z->Cv, b->P[r] + c, 128);
		}
		SYNC(m, u);
	}
	STAGE(4)
	if (!u) {
		llm_count.weight_bytes += (uint64_t)(2 * I / 32) * PANEL_BYTES(H);
		llm_count.macs += (uint64_t)2 * I * H * m->n;
	}
	MY_ROWS(r, m, u)
		m->aunit[r] = quant(b->P[r], b->A + r * I, I, 4.0f * l->uunit, 0);
	product(m, l->w2, H, I, m->n, b->T[0], 3 * H, u);
	MY_ROWS(r, m, u)
		add_normed(m, r, l->norm4, l->fnorm4, m->aunit[r] * l->fw2, u);
}

/* token t's embedding: 16 * (high nibble) + (low nibble), both centred, times group scale and column multiplier */
static const uint8_t *head_panel(const llm *m, int t) { return at(m, m->h->head + (uint64_t)(t / 32) * PANEL_BYTES(H)); }	/* the table lies in two pieces */
static inline int gscale(const uint8_t *p, int c, int g) { return ((const int8_t *)p)[128 + 128 * (g / 4) + 64 * (g % 4 / 2) + 2 * c + g % 2]; }

static void embed(llm *m, int t, int32_t *X, int16_t *Y)
{
	if (t < 0) {				/* not a word: row -1 - t of the picture */
		COPY((uint8_t *)X, (const uint8_t *)(m->seen + (size_t)(-1 - t) * H), 4 * H);
		return;
	}
	const uint8_t *p = head_panel(m, t), *q = p + 128 + H, *lo = at(m, m->h->lo) + (uint64_t)t * (H / 2);
	const int c = t % 32;
	int e;
	uint32_t k = split((float)((const uint32_t *)p)[c] * 16.0f * m->h->fhead, &e);
	for (int i = 0; i < H; i++) {
		int v = q[i / 8 * 128 + c * 4 + i % 4], w = lo[i / 8 * 4 + i % 4];
		v = i % 8 < 4 ? (v & 15) * 16 + (w & 15) : (v >> 4) * 16 + (w >> 4);
		Y[i] = gscale(p, c, i / 32) * (v - 136);
		X[i] = 0;
	}
	accum_s32(X, Y, H, (int)(k >> 1), -(e + 1));
}

/* the low half of a token's output value, which refines 16 * (the high half) */
static int32_t low_part(const llm *m, int t, const int8_t *a, const int32_t *gsum)
{
	const uint8_t *p = head_panel(m, t);
	int32_t v[H / 32], s = 0;
	row_q4(a, at(m, m->h->lo) + (uint64_t)t * (H / 2), H / 32, v);
	for (int g = 0; g < H / 32; g++)
		s += (v[g] - 8 * gsum[g]) * gscale(p, t % 32, g);
	return (int64_t)s * ((const uint32_t *)p)[t % 32] >> 16;
}

static void head_input(llm *m, int first, int u)
{
	struct mem *b = m->m;
	struct scratch *z = b->u + u;
	for (int r = first + u; r < m->n; r += m->k) {
		float f = rmsnorm(b->X[r], 1 / 1048576.0f, (const int16_t *)(at(m, m->h->fnorm)), m->h->ffnorm, m->h->eps, z->Xv, z->Y, H);
		m->aunit[r] = quant(z->Y, b->A + r * H, H, f, 0);
	}
	pack_rows(m, first, m->n - first, H, u);
}

static void output(llm *m, int first, int u)	/* the high nibbles choose TOPK candidates per row, the low nibbles decide */
{
	struct mem *b = m->m;
	const int rows = m->n - first, P = m->h->panels;
	SYNC(m, u);	/* the last row may be the other unit's: it still adds the last layer to it */
	STAGE(7)
	head_input(m, first, u);
	for (int r = first + u; r < m->n; r += m->k)
		for (int k = 0; k < TOPK; k++) {
			b->val[r][k] = INT32_MIN;
			m->id[r][k] = 0;
		}
	if (rows == 1 && m->signs) {	/* one row: 32 MB of signs name 64 tokens, their panels decide; 137 MB stay unread */
		int32_t look[LOOK];
		if (!u) {
			first_look(b->A + first * H, m->signs, (const uint16_t *)(m->signs + (size_t)((P * 32 + 127) / 128) * 32768), (P * 32 + 127) / 128, look);
			for (int i = 0; i < LOOK; i++) {
				SOON(head_panel(m, look[i]), PANEL_BYTES(H))
			}
			int32_t top = INT32_MIN;
			for (int i = 0; i < LOOK; i++) {
				panel_q4(b->A8, b->G, 1, H, head_panel(m, look[i]), b->TG[0], 256);
				int32_t v = b->TG[0][look[i] % 32] * 16 + low_part(m, look[i], b->A + first * H, b->G);
				if (i < TOPK) { m->id[first][i] = look[i]; m->fine[first][i] = v; }
				if (v > top || (v == top && look[i] < m->best[first])) { top = v; m->best[first] = look[i]; }
			}
		}
		SYNC(m, u);
		STAGE(5)
		return;
	}
	for (int t = 0; t < P; t += 8) {
		const int n = P - t < 8 ? P - t : 8;
		panels_q4(b->A8, b->G, rows, H, head_panel(m, t * 32), n * 32, b->TG[0], 256, u, m->k);
		SYNC(m, u);
		for (int r = first + u; r < m->n; r += m->k) {
			const int32_t *x = b->TG[r - first];
			int32_t *w = b->val[r];
			for (int c = 0; c < n * 32; c += 32) {
				if (!any_above(x + c, w[TOPK - 1]))
					continue;
				for (int i = c; i < c + 32; i++) {
					int k = TOPK - 1;
					if (x[i] <= w[k])
						continue;
					for (; k && w[k - 1] < x[i]; k--) {	/* sorted, largest first */
						w[k] = w[k - 1];
						m->id[r][k] = m->id[r][k - 1];
					}
					w[k] = x[i];
					m->id[r][k] = t * 32 + i;
				}
			}
		}
		SYNC(m, u);
	}
	STAGE(5)
	if (!u) {
		llm_count.weight_bytes += (uint64_t)P * PANEL_BYTES(H);
		llm_count.macs += (uint64_t)P * 32 * H * rows;
	}
	for (int r = first + u; r < m->n; r += m->k) {
		int32_t top = INT32_MIN;
		for (int k = 0; k < TOPK; k++) {
			int32_t v = b->val[r][k] * 16 + low_part(m, m->id[r][k], b->A + r * H, b->G + (r - first) * (H / 32));
			m->fine[r][k] = v;
			if (v > top || (v == top && m->id[r][k] < m->best[r])) {
				top = v;
				m->best[r] = m->id[r][k];
			}
		}
	}
	SYNC(m, u);
}

#ifdef PRINTS
static uint32_t prints[128]; static int printed;
static void print_(const llm *m) { uint32_t h = 2166136261u; for (int r = 0; r < m->n; r++) for (int i = 0; i < H; i++) h = (h ^ (uint32_t)m->m->X[r][i]) * 16777619u; if (printed < 128) prints[printed++] = h; }
#endif
int llm_forward(llm *m, const int32_t *tok, const int8_t *parent, int n, int head, int u)
{
	const struct file_head *h = m->h;
	const int16_t *rope = (const int16_t *)(at(m, h->rope));

	if (n < 1 || n > ROWS || m->pos + n > m->ctx)
		return 0;
	STAGE(6)
	SYNC_ALL(m, u);
	if (!u) {
		m->n = n;
		m->k = n > 1 ? m->units : 1;	/* one row: reading the weights is the limit, one unit does it */
		for (int r = 0; r < n; r++) {
			int p = parent ? parent[r] : r - 1;
			m->parent[r] = (int8_t)p;
			m->depth[r] = p < 0 ? 0 : m->depth[p] + 1;
			m->anc[r] = (p < 0 ? 0 : m->anc[p]) | 1u << r;
			m->slotpos[(m->pos + r) % RING] = -1;
		}
	}
	SYNC_ALL(m, u);
	if (u >= m->k)
		goto last;
	MY_ROWS(r, m, u) {
		embed(m, tok[r], m->m->X[r], m->m->u[u].Y);
		for (int k = 0; k < 2; k++)	/* position = 64 * a + b: tables [kind][128 rows for a, 64 for b][128] */
			rope_row(rope + (k * 192 + (m->pos + m->depth[r]) / 64) * HD, rope + (k * 192 + 128 + (m->pos + m->depth[r]) % 64) * HD, m->m->cs[k][r]);
	}
	for (int l = 0, a = 0, c = 0; l < L; l++) {
		const struct layer_file *f = h->layer + l;
		SOON(at(m, f->norm1), 2 * H)
		SOON(at(m, f->norm2), 4 * H)
		if (f->type == 'c') {
			SOON(at(m, f->aux), 14 * H)
			SOON(m->m->hist[c], 12 * H)
		}
#ifdef PRINTS
		SYNC(m, u);
		if (!u) print_(m);
		SYNC(m, u);
#endif
		normed_input(m, f->norm1, f->fnorm1, u);
		if (f->type == 'c')
			convolution(m, f, c++, l == L - 1 && !head, u);
		else
			attention(m, f, a++, u);
		if (l == L - 1 && !head)
			break;
		MY_ROWS(r, m, u)
			add_normed(m, r, f->norm2, f->fnorm2, m->aunit[r] * f->fm2, u);
#ifdef PRINTS
		SYNC(m, u);
		if (!u) print_(m);
		SYNC(m, u);
#endif
		feed_forward(m, f, u);
		if (m->tap && (l == 2 || l == 6 || l == 10 || l == 18 || l == 22))
			MY_ROWS(r, m, u)
				COPY((uint8_t *)(m->tap + ((size_t)r * 5 + (l == 18 ? 3 : l == 22 ? 4 : l / 4)) * H), (const uint8_t *)m->m->X[r], 4 * H);
	}
	if (head)
		output(m, head == 1 ? n - 1 : 0, u);
last:
	SYNC_ALL(m, u);
	return 1;
}

void llm_commit(llm *m, const uint8_t *row, int n)
{
	struct mem *b = m->m;
	for (int l = 0, a = 0; l < L; l++) {
		const int type = m->h->layer[l].type;
		if (type == 'c')
			continue;
		for (int i = 0; row && i < n; i++) {
			const int s = slot(type, m->pos + row[i]), d = slot(type, m->pos + i), N = m->slots[a];
			if (s == d)
				continue;
			for (int h = 0; h < NK; h++) {
				uint8_t *k = m->K[a] + (size_t)h * N * HD, *v = m->V[a] + (size_t)h * N * HD;
				for (int j = 0; j < HD; j++) {
					k[d / 32 * 4096 + j / 4 * 128 + d % 32 * 4 + j % 4] = k[s / 32 * 4096 + j / 4 * 128 + s % 32 * 4 + j % 4];
					v[vplace(N, d, j)] = v[vplace(N, s, j)];
				}
				m->KS[a][h * N + d] = m->KS[a][h * N + s];
				m->VS[a][h * N + d] = m->VS[a][h * N + s];
			}
		}
		a++;
	}
	for (int c = 0; c < NCONV; c++) {	/* the last six of (history, kept rows) */
		for (int j = 0; j < 6; j++) {
			const int s = j + n - 6;	/* index among the kept rows, negative: history */
			const int16_t *x = s >= 0 ? b->conv[c][row ? row[s] : s] : b->hist[c][j + n];
			m->hunit[c][j] = s >= 0 ? m->cunit[c][row ? row[s] : s] : m->hunit[c][j + n];
			COPY((uint8_t *)b->hist[c][j], (const uint8_t *)x, 2 * H);
		}
	}
	for (int i = 0; i < n; i++)
		m->slotpos[(m->pos + i) % RING] = m->pos + i;
	m->pos += n;
}

void llm_logits(llm *m, int row, float *out)
{
	struct mem *b = m->m;
	const int k = m->k;
	m->k = 1;
	head_input(m, 0, 0);
	pack_rows(m, row, 1, H, 0);
	for (int t = 0; t < (int)m->h->panels; t++) {
		panel_q4(b->A8, b->G, 1, H, head_panel(m, t * 32), b->TG[0], 256);
		for (int c = 0; c < 32; c++)
			out[t * 32 + c] = (float)(b->TG[0][c] * 16 + low_part(m, t * 32 + c, b->A + row * H, b->G)) * m->aunit[row] * m->h->fhead;
	}
	m->k = k;
}

#include "draft.c"
#include "eye.c"
