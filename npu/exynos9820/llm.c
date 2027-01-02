/* SPDX-License-Identifier: GPL-3.0-or-later */
/* llm.c: LFM3-1.7B forward pass.  Between the big products every row carries 16-bit numbers and one float: its unit. */
#include "llm.h"
#include "ops.h"
#include "nl.h"
#include <arm_neon.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

struct llm_count llm_count;

struct mem {			/* everything lives in the work buffer, 128-byte aligned */
	int32_t X[ROWS][H];		/* residual stream, Q20 */
	float mind[H];			/* the last row behind layer MIND */
	int32_t T[ROWS][3 * H];		/* output of a big product */
	int32_t Z[H];
	int16_t P[ROWS][I], Y[H], Bv[H], Cv[H], Xv[H];
	int8_t A[ROWS * I];		/* 8-bit rows, packed without gaps */
	int8_t A8[ROWS * I];		/* ... eight rows interleaved */
	int32_t G[ROWS * I / 32];
	int16_t G16[ROWS][128], U16[ROWS][128], S16[128];
	int32_t TG[ROWS][128], TU[ROWS][128];
	int8_t Q[NK][ROWS * 4][HD];
	int32_t QS[NK][ROWS * 4];
	int16_t cs[2][ROWS][HD];	/* position rows of both kinds of attention */
	int32_t O[ROWS][NQ][HD];
	int16_t conv[NCONV][ROWS][H];	/* gated inputs of the rows not yet kept */
	int16_t hist[NCONV][6][H];	/* ... of the last six kept tokens */
	int32_t val[ROWS][TOPK];
};
struct llm {
	const uint8_t *f;
	const struct file_head *h;
	struct mem *m;
	int ctx, pos, n;
	int16_t parent[ROWS], depth[ROWS];
	int chain;			/* every row follows the one before: no tree */
	uint32_t anc[ROWS];
	int32_t slotpos[RING];		/* position held by each slot of the sliding layers, -1 none */
	float cunit[NCONV][ROWS], hunit[NCONV][6];
	float aunit[ROWS], ounit[ROWS][NQ];
	int32_t id[ROWS][TOPK], best[ROWS];
	uint8_t *K[NATT], *V[NATT];	/* caches: [head][slots rounded to 32][128] */
	uint16_t *KS[NATT], *VS[NATT];	/* their scales [head][slots] */
	int slots[NATT];
	int32_t *S;			/* attention scores of 8 rows */
	int16_t *p;
	uint16_t *w;
	int8_t *hi, *lo;
};

#define AL(x) (((x) + 127) & ~(size_t)127)
static size_t slots_of(int type, int ctx) { return type == 's' ? RING : (size_t)ctx + ROWS; }

size_t llm_size(int ctx)
{
	size_t T = slots_of('f', ctx), n = AL(sizeof(struct llm)) + AL(sizeof(struct mem)) + AL(T * 9 * 4) + 2 * AL(T * 2) + 2 * AL(T);
	for (int l = 0, f = 6; l < NATT; l++, f--)
		n += (f > 0 ? T : RING) * (2 * NK * HD + 2 * NK * 2) + 4 * 128;
	return n;
}

llm *llm_init(void *work, const void *file, int ctx)
{
	uint8_t *b = work;
	llm *m = work;
	size_t T = slots_of('f', ctx);
	const struct file_head *h = file;

	b += AL(sizeof *m);
	m->f = file; m->h = h; m->ctx = ctx;
	m->m = (struct mem *)b; b += AL(sizeof(struct mem));
	m->S = (int32_t *)b; b += AL(T * 9 * 4);
	m->p = (int16_t *)b; b += AL(T * 2);
	m->w = (uint16_t *)b; b += AL(T * 2);
	m->hi = (int8_t *)b; b += AL(T);
	m->lo = (int8_t *)b; b += AL(T);
	for (int l = 0, a = 0; l < L; l++)
		if (h->layer[l].type != 'c') {
			size_t s = slots_of(h->layer[l].type, ctx);
			m->slots[a] = s;
			m->K[a] = b; b += s * NK * HD;
			m->V[a] = b; b += s * NK * HD;
			m->KS[a] = (uint16_t *)b; b += AL(s * NK * 2);
			m->VS[a++] = (uint16_t *)b; b += AL(s * NK * 2);
		}
	for (uint8_t *z = (uint8_t *)m->K[0]; z < b; z++)
		*z = 128;
	llm_rewind(m);
	return m;
}

int llm_pos(const llm *m) { return m->pos; }
int llm_best(const llm *m, int row) { return m->best[row]; }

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

/* two processes write one word: each keeps and reads its own half of every matrix. The rows, sums and results lie in shared memory; one word says go, one says done */
#include "nap.h"
enum { D_PRODUCT, D_WIDE, D_TABLE };
enum { MEMBERS = 6 };
struct team { uint32_t go __attribute__((aligned(128))); int banning, n, what, K, rows, N, stride; uint64_t off; int32_t *out; int share[MEMBERS + 1];	/* of 1000, rising; member 0 is the first process */
	struct { uint32_t done, asleep; int32_t val[TOPK], id[TOPK]; } each[MEMBERS] __attribute__((aligned(128)));
	uint8_t ban[128064]; };
static int edge(const struct team *t, int i, int units) { return i == t->n ? units : (t->share[i] * units + 500) / 1000; }	/* where member i begins */
static struct team *team;
static uint8_t no_team[128064]; uint8_t *llm_ban = no_team; int llm_banning;	/* bits of each word, and the bits that may not be chosen now */
static void panels(const uint8_t *f, const struct mem *b, uint64_t off, int K, int rows, int from, int to, int32_t *out, int stride) { for (int c = from; c < to; c += 32) panel_q4(b->A8, b->G, rows, K, f + off + (uint64_t)(c / 32) * PANEL_BYTES(K), out + c, stride); }
static void wide(const llm *m, const uint8_t *f, int layer, int from, int to);
static void search(const llm *m, const uint8_t *f, int from, int to, int32_t *val, int32_t *id, const uint8_t *ban, int banning);
static void post(int what) { team->what = what; team->banning = llm_banning; const uint32_t g = team->go + 1; __atomic_store_n(&team->go, g, __ATOMIC_SEQ_CST); int z = 0; for (int i = 1; i < team->n; i++) z |= __atomic_load_n(&team->each[i].asleep, __ATOMIC_SEQ_CST); if (z) wake(&team->go); }
static void joined(void) { for (int i = 1; i < team->n; i++) while (__atomic_load_n(&team->each[i].done, __ATOMIC_ACQUIRE) != team->go) __asm__ volatile("yield"); }
size_t llm_team_size(void) { return sizeof(struct team); }
void llm_team(void *shared, int n, const int *share) { team = shared; llm_ban = team->ban; team->n = n; for (int i = 0; i <= n; i++) team->share[i] = share[i]; }
void llm_member(const llm *m, const uint8_t *f, void *shared, int me)	/* the other process: never returns; f: its half of the weights, at the same places as in the file */
{
	struct team *t = shared; uint32_t seen = 0; team = 0;
	for (;;) {
		const uint32_t g = next_go(&t->go, &t->each[me].asleep, seen);
		if (t->what == D_PRODUCT) panels(f, m->m, t->off, t->K, t->rows, 32 * edge(t, me, t->N / 32), 32 * edge(t, me + 1, t->N / 32), t->out, t->stride);
		else if (t->what == D_WIDE) wide(m, f, t->K, 128 * edge(t, me, I / 128), 128 * edge(t, me + 1, I / 128));
		else search(m, f, edge(t, me, (int)((const struct file_head *)f)->panels), edge(t, me + 1, (int)((const struct file_head *)f)->panels), t->each[me].val, t->each[me].id, t->ban, t->banning);
		seen = g; __atomic_store_n(&t->each[me].done, g, __ATOMIC_RELEASE);
	}
}
void llm_whole(void *t) { ((struct team *)t)->n = 1; }	/* a team of one: everything */
/* the parts of the file that member i of t reads: place and length; returns how many */
int llm_parts(const struct file_head *h, const void *shared, int i, uint64_t (*at)[2])
{
	const struct team *t = shared; int n = 0;
	for (int l = 0; l < L; l++) {
		const struct layer_file *y = h->layer + l; const int N1 = y->type == 'c' ? 3 * H : KQVG;
		#define PART(o, units, each) { const uint64_t a = edge(t, i, units), b = edge(t, i + 1, units); at[n][0] = (o) + a * (each); at[n++][1] = (b - a) * (each); }
		PART(y->m1, N1 / 32, PANEL_BYTES(H)) PART(y->m2, H / 32, PANEL_BYTES(H)) PART(y->w13, I / 128, 8ull * PANEL_BYTES(H)) PART(y->w2, H / 32, PANEL_BYTES(I))
	}
	return n;
}
static void pack_rows(llm *m, int first, int rows, int K)	/* the rows a product reads: interleaved, with their group sums */
{
	struct mem *b = m->m;
	for (int r = 0; r < rows; r++)
		group_sums(b->A + (size_t)(first + r) * K, K, b->G + (size_t)r * K / 32);
	pack8(b->A + (size_t)first * K, K, rows, K, b->A8);
}

static void product(llm *m, uint64_t off, int N, int K, int rows, int32_t *out, int stride)
{
	pack_rows(m, 0, rows, K);
	const int half = team ? 32 * edge(team, 1, N / 32) : N;
	if (team) { team->off = off; team->K = K; team->rows = rows; team->N = N; team->out = out; team->stride = stride; post(D_PRODUCT); }
	panels(m->f, m->m, off, K, rows, 0, half, out, stride);
	if (team) joined();
	llm_count.weight_bytes += (uint64_t)(N / 32) * PANEL_BYTES(K);
	llm_count.macs += (uint64_t)N * K * rows;
}

static void add_normed(llm *m, int r, uint64_t norm, float fnorm, float unit)	/* X += norm(T) */
{
	struct mem *b = m->m;
	float u = rmsnorm(b->T[r], unit, (const int16_t *)(m->f + norm), fnorm, m->h->eps, b->Xv, b->Y, H) * 1048576.0f;
	int e;
	uint32_t k = split(u, &e);
	accum_s32(b->X[r], b->Y, H, (int)(k >> 1), -(e + 1));
}

static void normed_input(llm *m, uint64_t norm, float fnorm)	/* A = 8-bit norm(X) */
{
	struct mem *b = m->m;
	for (int r = 0; r < m->n; r++) {
		float u = rmsnorm(b->X[r], 1 / 1048576.0f, (const int16_t *)(m->f + norm), fnorm, m->h->eps, b->Xv, b->Y, H);
		m->aunit[r] = quant(b->Y, b->A + r * H, H, u, 0);
	}
}

static float to16(const int32_t *x, int16_t *y, int n, float unit)	/* 32 -> 16 bits, whole range */
{
	uint32_t mx = maxabs_s32(x, n);
	float f = mx ? 32766.0f * rcp((float)mx) : 1;
	scale_by(x, y, n, f);
	return unit * rcp(f);
}

static void convolution(llm *m, const struct layer_file *l, int c)
{
	struct mem *b = m->m;
	const int16_t *w = (const int16_t *)(m->f + l->aux);

	product(m, l->m1, 3 * H, H, m->n, b->T[0], 3 * H);
	for (int r = 0; r < m->n; r++) {	/* gated input: first part times third part */
		float u = m->aunit[r] * l->fm1, ub = to16(b->T[r], b->Bv, H, u), ux = to16(b->T[r] + 2 * H, b->Xv, H, u);
		mulq15_s16(b->Bv, b->Xv, b->conv[c][r], H);
		m->cunit[c][r] = ub * ux * 32768.0f;
	}
	for (int r = 0; r < m->n; r++) {
		const int16_t *g[7];
		float s[7], mx = 0, u;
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
		fir_s16(g, w, k, b->Z, H);
		u = to16(b->Z, b->Bv, H, mx * l->ffir * (65536.0f / 65535.0f));
		u *= to16(b->T[r] + H, b->Cv, H, m->aunit[r] * l->fm1);
		mulw_s16(b->Bv, b->Cv, b->Z, H);
		u = to16(b->Z, b->Y, H, u);
		m->ounit[r][0] = quant(b->Y, b->A + r * H, H, u, 0);
	}
	for (int r = 0; r < m->n; r++)
		m->aunit[r] = m->ounit[r][0];
	product(m, l->m2, H, H, m->n, b->T[0], 3 * H);
}

static float sigmoid(const llm *m, float x)	/* the gates: 16 numbers per row */
{
	x *= 2048.0f;
	return (float)lut((const int16_t *)(m->f + m->h->sigm), (int16_t)(x < -32768.0f ? -32768 : x > 32767.0f ? 32767 : (int)x)) * (1.0f / 32768.0f);
}

static int slot(int type, int pos) { return type == 's' ? pos % RING : pos; }

static void attention_core(llm *m, const struct layer_file *l, int a)	/* from q, k, v and gate in T to the input of the last product in A */
{
	struct mem *b = m->m;
	const int16_t *qn = (const int16_t *)(m->f + l->aux), *kn = qn + HD, *expo = (const int16_t *)(m->f + m->h->expo);
	const int type = l->type, slots = m->slots[a], full = (m->pos + m->n + 31) & ~31, T = type == 's' && full > RING ? RING : full;	/* the ring is not searched before it is filled */
	const float kunit = l->fk * (11.3137085f * 32768.0f / 127.0f / 65535.0f);	/* a normed key's norm is at most sqrt(128) max(g) */
	static float qunit[ROWS][NQ];

	for (int r = 0; r < m->n; r++) {
		const int16_t *cs = b->cs[type == 's'][r];
		const int s = slot(type, m->pos + r);
		float u = m->aunit[r] * l->fm1, v;
		for (int h = 0; h < NQ + NK; h++) {
			int8_t *q = h < NQ ? b->Q[h / 4][r * 4 + h % 4] : (int8_t *)b->Z;
			int32_t *t = b->T[r] + h * HD;
			v = rmsnorm(t, u, h < NQ ? qn : kn, h < NQ ? l->fq : l->fk, m->h->eps, b->Xv, b->Y, HD);
			for (int i = 0; i < HD; i++)		/* room for the rotation: 15 bits */
				b->Bv[i] = b->Y[i] >> 1;
			rope_s16(b->Bv, cs, b->Cv);
			v = quant(b->Cv, q, HD, 2 * v, h < NQ ? &b->QS[h / 4][r * 4 + h % 4] : 0);
			if (h < NQ) {
				qunit[r][h] = v;
			} else {
				uint8_t *k = m->K[a] + (size_t)(h - NQ) * slots * HD + s / 32 * 32 * HD + s % 32 * 4;
				float z = v * rcp(kunit) + 0.5f;
				for (int i = 0; i < HD; i++)
					k[i / 4 * 128 + i % 4] = (uint8_t)(q[i] + 128);
				m->KS[a][(h - NQ) * slots + s] = z > 65535 ? 65535 : (uint16_t)z;
			}
		}
		for (int h = 0; h < NK; h++) {
			int8_t *q = (int8_t *)b->Z;
			uint8_t *k = m->V[a] + (size_t)h * slots * HD + s / 4 * 128 + s % 4;
			float z = quant(b->Cv, q, HD, to16(b->T[r] + (NQ + NK + h) * HD, b->Cv, HD, u), 0);
			for (int i = 0; i < HD; i++)
				k[(size_t)(i / 32) * slots * 32 + i % 32 * 4] = (uint8_t)(q[i] + 128);
			z = z * rcp(l->vunit) + 0.5f;
			m->VS[a][h * slots + s] = z > 65535 ? 65535 : (uint16_t)z;
		}
	}
	for (int g = 0; g < NK; g++)
		for (int r0 = 0; r0 < m->n * 4; r0 += 8) {
			const int rows = m->n * 4 - r0 < 8 ? m->n * 4 - r0 : 8;
			for (int t = 0; t < T; t += 32)
				scores_block(b->Q[g][r0], b->QS[g] + r0, rows, m->K[a] + ((size_t)g * slots + t) * HD, m->KS[a] + g * slots + t, m->S + t * 8);
			for (int i = 0; i < rows; i++) {
				const int r = (r0 + i) / 4, h = g * 4 + i % 4, p = m->pos + m->depth[r];
				int32_t *s = m->S + 8 * (size_t)T;		/* one row, gathered behind the blocks */
				int e, sh;
				uint32_t k, sum, mx, ws;
				float f;
				for (int t = 0; t < T; t += 32)
					for (int j = 0; j < 32; j++)
						s[t + j] = m->S[t * 8 + i * 32 + j];
				if (type == 's') {		/* only tokens at most 255 back */
					for (int t = 0; t < T; t++)
						if (m->slotpos[t] < 0 || m->slotpos[t] <= p - WIN)
							s[t] = -(1 << 30);
				} else
					for (int t = m->pos; t < T; t++)
						s[t] = -(1 << 30);
				for (int j = r; j >= 0; j = m->chain ? j - 1 : m->parent[j]) {	/* the row itself and what it follows */
						int t = slot(type, m->pos + j);
						s[t] = m->S[t / 32 * 32 * 8 + i * 32 + t % 32];
					}
				k = split(qunit[r][h] * kunit * (128.0f / 11.3137085f * 4096.0f), &e);	/* to Q12 */
				sh = -e - 15;
				if (sh < 0) { sh = 0; k = 65535; }
				sum = softmax_s16(s, T, sh, k, expo, m->p);
				ws = weigh_s16(m->p, m->VS[a] + g * slots, m->w, T, &mx);
				f = 16383.0f * rcp((float)(mx ? mx : 1));
				if (f * (float)ws > 4194304.0f)
					f = 4194304.0f * rcp((float)ws);
				k = split(f, &e);
				ws = split_u14(m->w, T, k, -e, m->hi, m->lo);
				for (int d = 0; d < 4; d++)
					values_block(m->hi, m->lo, ws, T, m->V[a] + ((size_t)g * slots * 4 + (size_t)d * slots) * 32, b->O[r][h] + d * 32);
				m->ounit[r][h] = 32768.0f * l->vunit * rcp(f * (float)sum)
					* sigmoid(m, (float)b->T[r][(NQ + 2 * NK) * HD + h] * m->aunit[r] * l->fm1);
			}
			llm_count.cache_bytes += (uint64_t)T * HD * 2;
			llm_count.macs += (uint64_t)T * HD * 3 * rows;
		}
	for (int r = 0; r < m->n; r++) {		/* all heads to one unit, then 8 bits */
		float big = 1e-30f;
		for (int h = 0; h < NQ; h++) {
			float v = (float)maxabs_s32(b->O[r][h], HD) * m->ounit[r][h];
			big = v > big ? v : big;
		}
		for (int h = 0; h < NQ; h++)
			scale_by(b->O[r][h], b->Y + h * HD, HD, m->ounit[r][h] * 32766.0f * rcp(big));
		m->aunit[r] = quant(b->Y, b->A + r * H, H, big * (1.0f / 32766.0f), 0);
	}
}
static void attention(llm *m, const struct layer_file *l, int a)
{
	product(m, l->m1, KQVG, H, m->n, m->m->T[0], 3 * H);
	attention_core(m, l, a);
	product(m, l->m2, H, H, m->n, m->m->T[0], 3 * H);
}

static void wide(const llm *m, const uint8_t *f, int layer, int from, int to)	/* gate and up, 128 columns at a time; numbers in between stay in this process */
{
	const struct mem *b = m->m; const struct layer_file *l = m->h->layer + layer; static int32_t g[ROWS][128] __attribute__((aligned(128))), v[ROWS][128] __attribute__((aligned(128))); static int16_t g16[128] __attribute__((aligned(128))), v16[128] __attribute__((aligned(128))), s16[128] __attribute__((aligned(128)));
	const struct file_head *h = (const struct file_head *)f; l = h->layer + layer; const int16_t *sig = (const int16_t *)(f + h->sigm); const uint8_t *p = f + l->w13 + (uint64_t)(from / 16) * PANEL_BYTES(H);
	for (int c = from; c < to; c += 128) {
		for (int j = 0; j < 128; j += 32, p += 2 * PANEL_BYTES(H)) { panel_q4(b->A8, b->G, m->n, H, p, g[0] + j, 128); panel_q4(b->A8, b->G, m->n, H, p + PANEL_BYTES(H), v[0] + j, 128); }
		for (int r = 0; r < m->n; r++) { const float u = m->aunit[r] * l->fw13; scale_by(g[r], g16, 128, u * 1024.0f); scale_by(v[r], v16, 128, u * rcp(l->uunit)); swish_s16(g16, 128, 1, sig, s16); mulr12_s16(s16, v16, ((struct mem *)b)->P[r] + c, 128); }
	}
}
static void feed_forward(llm *m, const struct layer_file *l)
{
	struct mem *b = m->m;
	const int16_t *sig = (const int16_t *)(m->f + m->h->sigm);
	const uint8_t *p = m->f + l->w13;

	normed_input(m, l->norm3, l->fnorm3);
	pack_rows(m, 0, m->n, H);
	if (team) { team->K = (int)(l - m->h->layer); post(D_WIDE); wide(m, m->f, team->K, 0, 128 * edge(team, 1, I / 128)); joined(); }
	else for (int c = 0; c < I; c += 128) {
		for (int j = 0; j < 128; j += 32, p += 2 * PANEL_BYTES(H)) {	/* gate and up panels take turns in the file */
			panel_q4(b->A8, b->G, m->n, H, p, b->TG[0] + j, 128);
			panel_q4(b->A8, b->G, m->n, H, p + PANEL_BYTES(H), b->TU[0] + j, 128);
		}
		for (int r = 0; r < m->n; r++) {
			float u = m->aunit[r] * l->fw13;
			scale_by(b->TG[r], b->G16[r], 128, u * 1024.0f);
			scale_by(b->TU[r], b->U16[r], 128, u * rcp(l->uunit));
			swish_s16(b->G16[r], 128, 1, sig, b->S16);
			mulr12_s16(b->S16, b->U16[r], b->P[r] + c, 128);
		}
	}
	llm_count.weight_bytes += (uint64_t)(2 * I / 32) * PANEL_BYTES(H);
	llm_count.macs += (uint64_t)2 * I * H * m->n;
	for (int r = 0; r < m->n; r++)
		m->aunit[r] = quant(b->P[r], b->A + r * I, I, 4.0f * l->uunit, 0);
	product(m, l->w2, H, I, m->n, b->T[0], 3 * H);
	for (int r = 0; r < m->n; r++)
		add_normed(m, r, l->norm4, l->fnorm4, m->aunit[r] * l->fw2);
}

/* token t's embedding: 16 * (high nibble) + (low nibble), both centred, times group scale and column multiplier */
static const uint8_t *head_panel(const llm *m, int t) { return m->f + m->h->head + (uint64_t)(t / 32) * PANEL_BYTES(H); }
static inline int gscale(const uint8_t *p, int c, int g) { return ((const int8_t *)p)[128 + 128 * (g / 4) + 64 * (g % 4 / 2) + 2 * c + g % 2]; }

static void embed(llm *m, int t, int32_t *X)
{
	const uint8_t *p = head_panel(m, t), *q = p + 128 + H, *lo = m->f + m->h->lo + (uint64_t)t * (H / 2);
	const int c = t % 32;
	int e;
	uint32_t k = split((float)((const uint32_t *)p)[c] * 16.0f * m->h->fhead, &e);
	for (int i = 0; i < H; i++) {
		int v = q[i / 8 * 128 + c * 4 + i % 4], w = lo[i / 8 * 4 + i % 4];
		v = i % 8 < 4 ? (v & 15) * 16 + (w & 15) : (v >> 4) * 16 + (w >> 4);
		m->m->Y[i] = gscale(p, c, i / 32) * (v - 136);
		X[i] = 0;
	}
	accum_s32(X, m->m->Y, H, (int)(k >> 1), -(e + 1));
}

/* the low half of a token's output value, which refines 16 * (the high half) */
static int32_t low_part(const llm *m, int t, const int8_t *a, const int32_t *gsum)
{
	const uint8_t *p = head_panel(m, t);
	int32_t v[H / 32], s = 0;
	row_q4(a, m->f + m->h->lo + (uint64_t)t * (H / 2), H / 32, v);
	for (int g = 0; g < H / 32; g++)
		s += (v[g] - 8 * gsum[g]) * gscale(p, t % 32, g);
	return (int64_t)s * ((const uint32_t *)p)[t % 32] >> 16;
}

static void head_input(llm *m, int first)
{
	struct mem *b = m->m;
	for (int r = first; r < m->n; r++) {
		float u = rmsnorm(b->X[r], 1 / 1048576.0f, (const int16_t *)(m->f + m->h->fnorm), m->h->ffnorm, m->h->eps, b->Xv, b->Y, H);
		m->aunit[r] = quant(b->Y, b->A + r * H, H, u, 0);
	}
	pack_rows(m, first, m->n - first, H);
}

#include "block.h"

static void search(const llm *m, const uint8_t *f, int from, int to, int32_t *val, int32_t *id, const uint8_t *ban, int banning)	/* one row: the best TOPK of these panels, largest first */
{
	const struct mem *b = m->m; const uint8_t *p = f + ((const struct file_head *)f)->head + (uint64_t)from * PANEL_BYTES(H); static int32_t z[32] __attribute__((aligned(128)));
	for (int k = 0; k < TOPK; k++) { val[k] = INT32_MIN; id[k] = 0; }
	for (int t = from; t < to; t++, p += PANEL_BYTES(H)) {
		panel_q4(b->A8, b->G, 1, H, p, z, 32); int32x4_t big = vld1q_s32(z); for (int c = 4; c < 32; c += 4) big = vmaxq_s32(big, vld1q_s32(z + c));
		if (vmaxvq_s32(big) <= val[TOPK - 1]) continue;
		for (int c = 0; c < 32; c++) { int k = TOPK - 1; if (z[c] <= val[k] || (banning & ban[t * 32 + c])) continue; for (; k && val[k - 1] < z[c]; k--) { val[k] = val[k - 1]; id[k] = id[k - 1]; } val[k] = z[c]; id[k] = t * 32 + c; }
	}
}
static void output(llm *m, int first)	/* the high nibbles choose TOPK candidates per row, the low nibbles decide */
{
	struct mem *b = m->m;
	const int rows = m->n - first;
	head_input(m, first);
	for (int r = first; r < m->n; r++)
		for (int k = 0; k < TOPK; k++) {
			b->val[r][k] = INT32_MIN;
			m->id[r][k] = 0;
		}
	if (team && rows == 1) {
		static int32_t v1[TOPK], i1[TOPK]; post(D_TABLE); search(m, m->f, 0, edge(team, 1, (int)m->h->panels), v1, i1, llm_ban, llm_banning); joined();
		for (int e = 1; e < team->n; e++) for (int q = 0; q < TOPK; q++) { const int32_t v = team->each[e].val[q]; int k = TOPK - 1; if (v <= v1[k]) break; for (; k && v1[k - 1] < v; k--) { v1[k] = v1[k - 1]; i1[k] = i1[k - 1]; } v1[k] = v; i1[k] = team->each[e].id[q]; }
		for (int k = 0; k < TOPK; k++) { b->val[first][k] = v1[k]; m->id[first][k] = i1[k]; }
	} else {
	for (int t = 0; t < (int)m->h->panels; t++) {
		panel_q4(b->A8, b->G, rows, H, head_panel(m, t * 32), b->TG[0], 128);
		for (int r = first; r < m->n; r++) {
			const int32_t *z = b->TG[r - first]; int32x4_t big = vld1q_s32(z);
			for (int c = 4; c < 32; c += 4) big = vmaxq_s32(big, vld1q_s32(z + c));
			if (vmaxvq_s32(big) <= b->val[r][TOPK - 1]) continue;
			for (int c = 0; c < 32; c++) {
				int32_t v = b->TG[r - first][c], *w = b->val[r];
				int k = TOPK - 1;
				if (v <= w[k])
					continue;
				for (; k && w[k - 1] < v; k--) {	/* sorted, largest first */
					w[k] = w[k - 1];
					m->id[r][k] = m->id[r][k - 1];
				}
				w[k] = v;
				m->id[r][k] = t * 32 + c;
			}
		}
	}
	}
	llm_count.weight_bytes += (uint64_t)m->h->panels * PANEL_BYTES(H);
	llm_count.macs += (uint64_t)m->h->panels * 32 * H * rows;
	for (int r = first; r < m->n; r++) {
		int32_t top = INT32_MIN;
		for (int k = 0; k < TOPK; k++) {
			if (llm_banning & llm_ban[m->id[r][k]]) continue;
			int32_t v = b->val[r][k] * 16 + low_part(m, m->id[r][k], b->A + r * H, b->G + (r - first) * (H / 32));
			if (v > top || (v == top && m->id[r][k] < m->best[r])) {
				top = v;
				m->best[r] = m->id[r][k];
			}
		}
	}
}


int llm_forward(llm *m, const int32_t *tok, const int16_t *parent, int n, int head)
{
	const struct file_head *h = m->h;
	const int16_t *rope = (const int16_t *)(m->f + h->rope);

	if (n < 1 || n > ROWS || m->pos + n > m->ctx)
		return 0;
	m->n = n; m->chain = !parent;
	for (int r = 0; r < n; r++) {
		int p = parent ? parent[r] : r - 1;
		m->parent[r] = (int16_t)p;
		m->depth[r] = p < 0 ? 0 : m->depth[p] + 1;
		m->anc[r] = (p < 0 ? 0 : m->anc[p]) | 1u << (r & 31);
		embed(m, tok[r], m->m->X[r]);
		for (int k = 0; k < 2; k++)	/* position = 64 * a + b: tables [kind][128 rows for a, 64 for b][128] */
			rope_row(rope + (k * 192 + (m->pos + m->depth[r]) / 64) * HD, rope + (k * 192 + 128 + (m->pos + m->depth[r]) % 64) * HD, m->m->cs[k][r]);
		m->slotpos[(m->pos + r) % RING] = -1;
	}
	if (nl_on() && n >= 8) {
		block_forward(m);
		if (head)
			output(m, head == 1 ? n - 1 : 0);
		return 1;
	}
	for (int l = 0, a = 0, c = 0; l < L; l++) {
		const struct layer_file *f = h->layer + l;
		normed_input(m, f->norm1, f->fnorm1);
		if (f->type == 'c')
			convolution(m, f, c++);
		else
			attention(m, f, a++);
		for (int r = 0; r < n; r++)
			add_normed(m, r, f->norm2, f->fnorm2, m->aunit[r] * f->fm2);
		feed_forward(m, f);
		for (int c = 0; l == MIND && c < H; c++)
			m->m->mind[c] = (float)m->m->X[n - 1][c];
	}
	if (head)
		output(m, head == 1 ? n - 1 : 0);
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
					v[(size_t)(j / 32) * N * 32 + d / 4 * 128 + j % 32 * 4 + d % 4] = v[(size_t)(j / 32) * N * 32 + s / 4 * 128 + j % 32 * 4 + s % 4];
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
			for (int i = 0; i < H; i++)
				b->hist[c][j][i] = x[i];
		}
	}
	for (int i = 0; i < n; i++)
		m->slotpos[(m->pos + i) % RING] = m->pos + i;
	m->pos += n;
}

void llm_logits(llm *m, int row, float *out)
{
	struct mem *b = m->m;
	head_input(m, 0);
	pack_rows(m, row, 1, H);
	for (int t = 0; t < (int)m->h->panels; t++) {
		panel_q4(b->A8, b->G, 1, H, head_panel(m, t * 32), b->TG[0], 128);
		for (int c = 0; c < 32; c++)
			out[t * 32 + c] = (float)(b->TG[0][c] * 16 + low_part(m, t * 32 + c, b->A + row * H, b->G)) * m->aunit[row] * m->h->fhead;
	}
}


/* the text read so far as one piece of memory, to come back to it later, also from a file; at most llm_size(ctx) bytes. The keys and values lie in blocks of 32 words */
static size_t state(llm *m, uint8_t *p, int take)
{
	const uint8_t *const p0 = p; int pos = m->pos;
	#define MOVE(a, len) { if (take) memcpy(a, p, len); else if (p0) memcpy(p, a, len); p += len; }
	MOVE(&pos, 4) if (take) m->pos = pos;
	MOVE(m->m->hist, sizeof m->m->hist) MOVE(m->hunit, sizeof m->hunit) MOVE(m->slotpos, sizeof m->slotpos)
	for (int a = 0; a < NATT; a++) for (int h = 0; h < NK; h++) {
		const size_t N = (size_t)m->slots[a], s = (size_t)(pos + 31) & ~(size_t)31, S = s < N ? s : N;
		MOVE(m->K[a] + h * N * HD, S * HD) for (int q = 0; q < 4; q++) MOVE(m->V[a] + h * N * HD + q * N * 32, S * 32) MOVE(m->KS[a] + h * N, S * 2) MOVE(m->VS[a] + h * N, S * 2)
	}
	#undef MOVE
	return (size_t)(p - p0);
}
size_t llm_state_size(const llm *m) { return state((llm *)m, NULL, 0); }
void llm_state_save(const llm *m, uint8_t *to) { state((llm *)m, to, 0); }
void llm_state_load(llm *m, const uint8_t *from) { state(m, (uint8_t *)from, 1); }
/* which side of a line the last row of the last pass lies on, by what the model holds behind layer MIND: line[H] and the line's place */
float llm_mind(const llm *m, const float *line)
{
	double size = 0, sum = 0; for (int c = 0; c < H; c++) size += (double)m->m->mind[c] * m->m->mind[c], sum += (double)m->m->mind[c] * line[c];
	return (float)(sum / sqrt(size > 0 ? size : 1) + line[H]);
}
/* how far the word `w` led before the best other word after the last pass, in natural units (the first step of an answer: a call, or plain words); -1e9: it was no candidate */
float llm_lead(const llm *m, int row, int w)
{
	const struct mem *b = m->m; int64_t mine = INT64_MIN, other = INT64_MIN;
	for (int k = 0; k < TOPK; k++) { const int64_t v = b->val[row][k] * 16 + low_part(m, m->id[row][k], b->A + row * H, b->G); if (m->id[row][k] == w) mine = v; else if (v > other) other = v; }
	return mine == INT64_MIN || other == INT64_MIN ? -1e9f : (float)(mine - other) * m->aunit[row] * m->h->fhead;
}
