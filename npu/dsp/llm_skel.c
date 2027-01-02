/* SPDX-License-Identifier: GPL-3.0-or-later */
/* llm_skel.c: LFM3 on the DSP */
#include "../engine/ops.c"
typedef int8_t s8; typedef uint8_t u8; typedef int16_t s16; typedef uint16_t u16; typedef int32_t s32; typedef uint32_t u32; typedef unsigned long long u64;
typedef struct { s32 corr; s16 r, sh; } rowq;
#pragma clang diagnostic ignored "-Wunused-function"
#define pack8 v_pack8
#include "ops_hvx.h"
#undef pack8
#include "llm_hvx.h"
#define maxabs_s16 v_maxabs_s16
#define quant_s16_s8 v_quant_s16_s8
#define swish_s16 l_swish_s16
#define pack8 l_pack8
#define panel_q4 v_panel_q4
#define panels_q4 v_panels_q4
#define scale32 v_scale32
#define any_above v_any_above
#define group_sums v_group_sums
#define row_q4 v_row_q4
#define maxabs_s32 v_maxabs_s32
#define scale_s32_s16 v_scale_s32_s16
#define sumsq_s16 v_sumsq_s16
#define mulq15_s16 v_mulq15_s16
#define mulr12_s16 v_mulr12_s16
#define mulw_s16 v_mulw_s16
#define accum_s32 v_accum_s32
#define fir_s16 v_fir_s16
#define rope_s16 v_rope_s16
#define rope_row v_rope_row
#define scores_block v_scores_block
#define softmax_s16 v_softmax_s16
#define weigh_s16 v_weigh_s16
#define split_u14 v_split_u14
#define values_block v_values_block
#define values_four v_values_four
#define weave v_weave
#define product8 v_product8
#define conv9_s16 v_conv9_s16
#define scores64 v_scores64
#define first_look v_first_look
#define dconv_s16 v_dconv_s16
#define shift_s32 v_shift_s32
#define max_s32 v_max_s32
#define follow16 v_follow16
#define STAGES
#define SYNC(m, u) { if ((m)->k == 2) meet(u); }
#define SYNC_ALL(m, u) { if ((m)->units == 2) meet(u); }
#define NEAR(p, n) l2f(p, n);
#define SOON(p, n) if (!u) l2f(p, n);
static void v_copy(u8 *to, const u8 *from, size_t n) { for (; n >= 128; n -= 128, to += 128, from += 128) ST(to, LD(from)); while (n--) *to++ = *from++; }
#define COPY v_copy
/* 64 KB that wide products use for their sums hold a block of keys or values during attention: from the cache two units at once read three times slower */
static const u8 *hold(int u, int k, const u8 *p, u32 n)
{
	u8 *to = (u8 *)own->acc; const u32 half = k > 1 ? n / 2 + 127 & ~127u : 0;
	if (k > 1) meet(u);
	v_copy(to + (u ? half : 0), p + (u ? half : 0), k > 1 && !u ? half : n - half);
	if (k > 1) meet(u);
	return to;
}
#define HOLD(m, u, p, n) hold(u, (m)->k, p, n)
#ifndef CHUNK
#define CHUNK 16
#endif
#include "../engine/optest.c"
#define rnd rnd_
#include "../engine/draft.h"
#include "../engine/llm.c"
typedef union { struct { void *pv; u32 nLen; } buf; u64 h64; } remote_arg;
extern int qurt_hvx_lock(int), qurt_hvx_unlock(void); extern u64 HAP_perf_get_pcycles(void), HAP_perf_get_time_us(void); extern int HAP_power_request(int, int, int);
/* asks for GB/s of memory traffic all the time: Hexagon SDK, HAP_power.h, "mips and bus bandwidth" request */
extern int HAP_power_set(void *, void *);
extern int qurt_mem_cache_clean(u32 addr, u32 size, int op, int type);	/* so that the CPU sees each word when it is written, and we see its stop sign */
#define SHOW(p) qurt_mem_cache_clean((u32)(p) & ~31u, 32, 0, 1)
#define LOOK(p) qurt_mem_cache_clean((u32)(p) & ~31u, 32, 1, 1)
void *memset(void *d, int c, size_t n) { u8 *p = d; while (n--) *p++ = c; return d; }

/* hearing and speaking share the vector units with us: between two passes unit 1 lets go of its own for a moment */
static void breathe(int u) { if (u) { qurt_hvx_unlock(); const u64 t = HAP_perf_get_time_us(); while (HAP_perf_get_time_us() - t < 15) ; qurt_hvx_lock(1); } }

extern void *HAP_request_VTCM(unsigned, unsigned); extern int HAP_release_VTCM(void *);
static volatile int own_ready;
/* 1: check the operations {out words}. 2: panel speed {rows, K, panels, loops} over the weights -> {us, pcycles}. 3: tokens */
__attribute__((visibility("default"))) int llm_skel_invoke(u32 sc, remote_arg *a)
{
	u32 *p = a[0].buf.pv; int i, r = 0;
	{ static int once; if (!once) { once = 1; HAP_power_request(100, 100, 100); } }
	if (qurt_hvx_lock(1)) return -2;
	if (own == &own_ram) { static volatile int asked; if (!asked) { asked = 1; void *v = HAP_request_VTCM(sizeof(own_t), 1); if (v) own = v; own_ready = v ? 1 : -1; } }
	switch (sc >> 24 & 31) {
	case 1: for (i = 0; op_name[i]; i++) ((u32 *)a[2].buf.pv)[i] = op_check(i, a[1].buf.pv); break;
	case 2: { /* {rows, inputs, panels, loops, unit, units, variant} */
		static u8 *W0; static s8 *X0; u8 *w = a[2].buf.pv; int K = p[1], B = PANEL_BYTES(K), u = p[4], k = p[5]; u64 *o = a[3].buf.pv; s8 *x = a[1].buf.pv; s32 *g = (s32 *)(x + 32 * 8192), *out = g + 32 * 256; (void)B;
		if (!u) { nends = 0; lonely = 0; W0 = w; X0 = x; } if (k > 1) { meet(u); w = W0; x = X0; g = (s32 *)(x + 32 * 8192); out = g + 32 * 256; } sum_calls += !u; if (k > 1) meet(u);
		o[0] = HAP_perf_get_time_us(); o[1] = HAP_perf_get_pcycles();
		for (u32 l = 0; l < p[3]; l++) for (u32 c = 0, z = p[2] >= 64 ? 64 : 4; c + z <= p[2]; c += z) { panels_q4(x, g, p[0], K, w + c * B, z * 32, out, p[7] ? p[7] : z * 32, u, k); if (k > 1) meet(u); }
		o[0] = HAP_perf_get_time_us() - o[0]; o[1] = lonely | (own_ready > 0 ? 256 : 0); if (!u) { u64 z = HAP_perf_get_time_us(); while (k > 1 && HAP_perf_get_time_us() - z < 200) ; came[0].n = came[1].n = 0; } break; }
	case 5: /* fallthrough: the same with p[4]: 1 = start from the kept text, 2 = keep the text after the prompt, 3 = both, 4 = go on from the text as it stands; p[5] = where in the work buffer */
	case 3: { /* {tokens in, most out, end token, context, state, where, unit, units}, tokens, work, pieces of the weights; out: tokens as they come (count first), times */
		
		static struct weights w; static draft *volatile G; static volatile u64 tg, tv; static volatile int halt; static int passes; static llm *M; static s32 *O; const int more = p[12] & 15, seen = p[12] >> 4; int np = p[6] ? 0 : (sc >> 16 & 255) - 3 - more; s32 *t = a[1].buf.pv, *o = p[6] ? 0 : a[3 + np + more].buf.pv; u64 *q = p[6] ? 0 : a[4 + np + more].buf.pv;	/* unit 1 brings only the tokens and works with unit 0's addresses */ int n = p[0], c, u = p[6], k = p[7]; if (!u) { O = o; } u8 *keep = u ? 0 : (u8 *)a[2].buf.pv + p[5];
		if (!u) {
			u32 from[PIECES + 1]; w.n = np; for (i = 0; i < np; i++) w.p[i] = a[3 + i].buf.pv;
			llm_cut((const void *)w.p[0], from); for (i = 0; i < np; i++) w.from[i] = from[i], ends[i] = w.p[i] + (from[i + 1] - from[i]); nends = np;
			halt = 0; passes = 0; q[0] = HAP_perf_get_time_us(); lonely = 0; M = p[4] & 5 ? llm_attach(a[2].buf.pv, &w, p[3]) : llm_init(a[2].buf.pv, &w, p[3]); if (p[4] & 1) llm_load(M, keep);
			tables((const s16 *)at(M, M->h->sigm), (const s16 *)at(M, M->h->expo)); M->units = k; M->k = k; llm_signs(M, more > seen ? a[3 + np].buf.pv : 0); llm_seen(M, seen ? a[2 + np + more].buf.pv : 0); G = 0; M->tap = 0;
			if (more - seen == 4 && !(p[4] & 2)) {	/* the drafter: its weights, and room for it: taps, then its own */
				static const float size[5] = { 0.03f, 0.047f, 0.064f, 0.167f, 0.3f }; u8 *g_ = a[6 + np].buf.pv; const struct draft_head *dh = a[4 + np].buf.pv;
				llm_taps(M, (s32 *)g_, size); G = draft_init(g_ + ROWS * 5 * H * 4, dh, a[5 + np].buf.pv, 1024, 48000, p[13] & 0xffffff); draft_restart(G, M->pos); ends[nends++] = (const u8 *)dh + dh->at[40]; ends[nends++] = (const u8 *)a[5 + np].buf.pv + (dh->end - dh->at[40]);
			} q[1] = HAP_perf_get_time_us(); llm_not = p[15] >= M->h->panels * 32 ? (const uint32_t *)t + p[0] + p[11] : 0;
		}
		if (k > 1) { meet(u); if (lonely) { r = -4; came[0].n = came[1].n = 0; break; } o = O; }
		for (i = 0; i < n; i += c) { c = n - i < CHUNK ? n - i : CHUNK; if (!llm_forward(M, t + i, 0, c, i + c == n && !(p[4] & 2), u)) { r = -3; break; } if (G && !(p[14] >> 16)) draft_context(G, M, 0, c, u); if (!u) llm_commit(M, 0, c); breathe(u); }
		if (!u) { q[2] = HAP_perf_get_time_us(); for (i = 0; i < 8; i++) q[12 + i] = stage_t[i], stage_t[i] = 0; const int row_ = (n - 1) % CHUNK;
			if ((p[14] & 8) && p[9] && M->tap) {		/* what the output has forgotten in a conversation still stands inside */
				const s32 *in = M->tap + ((size_t)row_ * 5 + 3) * H; const float *line = (const float *)((const s32 *)t + p[0] + p[11] + p[15] / 32); float d = 0, z = 0;
				for (i = 0; i < H; i++) { const float x = (float)in[i]; d += x * line[i]; z += x * x; }
				d = d * rsqrt(z) + line[H]; o[1] = d > 0 ? (s32)p[9] : llm_best_unless(M, row_, p[9], 99); llm_lead = d;
			}
			else o[1] = p[9] ? llm_best_unless(M, row_, p[9], (float)(s32)p[8] * 0.01f) : llm_best(M, row_);
			SHOW(o + 1); }
		if (p[4] & 2) { if (!u) { llm_save(M, keep); o[0] = llm_state(M); qurt_mem_cache_clean((u32)keep, o[0], 0, 1); q[3] = q[2]; } }
		else if (!r && p[14] >> 16) {		/* several answers side by side: every pass holds each of them from its first word on; nothing is added to the text */
			enum { MOST = 14 }; static s32 word[8][MOST], lead[8], row[ROWS]; static s8 from[ROWS]; static int len[8], last[8]; static volatile int rows; const int K = p[14] >> 16;
			const u32 *first = (const u32 *)t + p[0] + p[11] + p[15] / 32, *ends = first + 4096, *single = ends + 4096;
			#define IN(table, w) ((table)[(w) >> 5] >> ((w) & 31) & 1)
			if (!u) passes = 0;
			if (!u) for (int j = 0; j < K; j++) { word[j][0] = llm_nth(M, (n - 1) % CHUNK, j, first); lead[j] = (s32)(llm_lead * 1000); len[j] = word[j][0] >= 0; last[j] = len[j] ? 0 : -1; o[1 + j * 20 + 2] = -1; }
			for (;;) {
				if (!u) for (;;) {		/* when they do not fit any more, the least likely one stays as it is */
					rows = 0; int worst = -1; for (int j = 0; j < K; j++) if (last[j] >= 0) { rows += len[j]; worst = j; }
					if (rows <= ROWS) break;
					last[worst] = -1;
				}
				if (!u) { rows = 0; for (int j = 0; j < K; j++) if (last[j] >= 0) for (int x = 0; x < len[j]; x++) { row[rows] = word[j][x]; from[rows] = x ? rows - 1 : -1; last[j] = rows++; } }
				if (k > 1) meet(u);
				if (!rows) break;
				breathe(u);
				if (!llm_forward(M, row, (const int8_t *)from, rows, 2, u)) { r = -3; if (k > 1) meet(u); break; }
				if (k > 1) meet(u);
				if (!u) {
					for (int j = 0; j < K; j++) if (last[j] >= 0) {
						const int w = llm_best(M, last[j]), stop = w == (int)p[2] || (IN(ends, w) && !IN(single, word[j][len[j] - 1]));
						if (stop || len[j] == MOST) {
							s32 *to = o + 16384 + j * 5 * H; COPY((u8 *)to, (const u8 *)(M->tap + (size_t)last[j] * 5 * H), 4 * 5 * H); qurt_mem_cache_clean((u32)to, 4 * 5 * H, 0, 1);
							o[1 + j * 20 + 2] = w; last[j] = -1;
						} else word[j][len[j]++] = w;
					}
					passes++;
				}
			}
			if (!u) { for (int j = 0; j < K; j++) { s32 *g = o + 1 + j * 20; g[0] = lead[j]; g[1] = len[j]; for (int x = 0; x < len[j]; x++) g[3 + x] = word[j][x]; } qurt_mem_cache_clean((u32)o, 4 * (1 + 8 * 20), 0, 1); q[3] = HAP_perf_get_time_us(); q[19] = passes; }
		}
		else if (!r) {
			if (k > 1) meet(u);
			/* What the program knows of an action's text (brackets, names of fields, a time read out of the user's words) is laid down
			 * behind the last token, and one pass checks all of it.  A rule: {length of its sign, of its text, first and last forced
			 * place, sign, text}.  The model's own word counts at the first difference, except in the forced places. */
			static s32 row[16]; static s8 from[16]; static u8 path[16]; static volatile int rows, over, kept, chain; static const s32 *rule; const s32 *rules = t + p[0]; int nr = p[10], inside = 0; u64 t0 = 0;
			if (!u) over = 0, tg = tv = 0;
#define MIND(which, row) if ((p[14] & 2) && !u && G) { s32 *to_ = o + 16384 + (which) * 5 * H; COPY((u8 *)to_, (const u8 *)(M->tap + (size_t)(row) * 5 * H), 4 * 5 * H); qurt_mem_cache_clean((u32)to_, 4 * 5 * H, 0, 1); }
			static int proper; if (!u) proper = 0;
			const u32 *stops = p[14] & 4 ? (const u32 *)t + p[0] + p[11] + p[15] / 32 : 0;
			#define ENDS(w) ((w) == (int)p[2] || (stops && (stops[(w) >> 5] >> ((w) & 31) & 1)))
			for (i = 1;;) {
				if (!u) {
					over = halt || i >= (int)p[1] || ENDS(o[i]) || (i == 1 && (p[14] & (o[1] == (s32)p[9] ? 32 : 16))); rows = 1; row[0] = o[i]; rule = 0; inside |= o[i] == (s32)p[9]; t0 = HAP_perf_get_time_us();
					if (inside && !over) { const s32 *z = rules; for (int k_ = 0; k_ < nr && !rule; k_++, z += 4 + z[0] + z[1]) { int h = z[0]; if (h > i) continue; while (h && z[4 + h - 1] == o[i - z[0] + h]) h--; if (!h) rule = z; } }
					if (rule) { int d = rule[1]; if (d > 15) d = 15; if (i + d + 1 >= (int)p[1]) d = 0; for (int k_ = 0; k_ < d; k_++) row[1 + k_] = rule[4 + rule[0] + k_]; rows = 1 + d; }
					chain = rule != 0 || !G;
				}
				if (k > 1) meet(u);
				if (over) break;
				breathe(u);
				if (!chain) { int n_ = draft_tree(G, M, row[0], 8, p[13] >> 24 ? p[13] >> 24 : 7, row, (int8_t *)from, u); if (!u) rows = n_; if (k > 1) meet(u); if (!u) { u64 z = HAP_perf_get_time_us(); tg += z - t0; t0 = z; } }
				if (!llm_forward(M, row, chain ? 0 : (const int8_t *)from, rows, 2, u)) { over = 1; if (k > 1) meet(u); break; }
				if (!u) {
					int a_ = 0, r_ = 0; path[0] = 0;
					if (chain) { while (a_ < rows - 1 && row[1 + a_] != (int)p[2] && (llm_best(M, a_) == row[1 + a_] || (a_ >= rule[2] && a_ < rule[3]))) a_++, path[a_] = a_; r_ = a_; }	/* the end mark is never passed: it comes out as the last word */
					else for (;;) { int want = llm_best(M, r_), hit = 0; for (int k_ = 1; k_ < rows; k_++) if (from[k_] == r_ && row[k_] == want) hit = k_; if (!hit || ENDS(want) || i + a_ + 2 >= (int)p[1]) break; path[++a_] = hit; r_ = hit; }
					for (int k_ = 1; k_ <= a_; k_++) { o[i + k_] = row[path[k_]]; SHOW(o + i + k_); } o[i + 1 + a_] = llm_best(M, r_); SHOW(o + i + 1 + a_); i += 1 + a_; passes++; kept = 1 + a_;
					LOOK(o + 16000); halt = o[16000] == 1;
				}
				if (k > 1) meet(u);
				if (G) draft_context(G, M, path, kept, u);
				MIND(1, path[kept - 1])
				if (stops && !u) for (int x = 0; x < kept && proper < 2; x++) {		/* row path[x] read the word o[i - kept + x]; the next one followed from it */
					const s32 w = o[i - kept + x], next = o[i - kept + x + 1];
					#define TABLE(j, w) (stops[4096 * (j) + ((w) >> 5)] >> ((w) & 31) & 1)
					if (TABLE(1, w)) { proper = 1; continue; }
					if (proper == 1 && (next == (s32)p[2] || (TABLE(2, next) && !TABLE(3, w)))) { MIND(0, path[x]) proper = 2; o[16100] = 1; SHOW(o + 16100); }
				}
				if (!u) { llm_commit(M, path, kept); tv += HAP_perf_get_time_us() - t0; }
				if (k > 1) meet(u);
			}
			if (!u) { q[3] = 0; q[17] = (u64)(s32)((llm_lead + 100) * 100); q[16] = tg; q[18] = tv; q[19] = passes; for (int j_ = 0; j_ < 4; j_++) { ((u32 *)o)[15908 + j_] = (u32)(astage_t[j_] / 1190 / (passes ? passes : 1)); astage_t[j_] = 0; } for (int j_ = 0; j_ < 8; j_++) { ((u32 *)o)[15900 + j_] = (u32)(dstage_t[j_] / 1190 / (passes ? passes : 1)); dstage_t[j_] = 0; } o[0] = i; q[3] = HAP_perf_get_time_us(); for (i = 0; i < 8; i++) q[4 + i] = stage_t[i]; }
		}
		if (k > 1) { meet(u); if (u) { } }
		if (!u)
		if (lonely) r = -4;
		if (!u) { u64 z = HAP_perf_get_time_us(); while (k > 1 && HAP_perf_get_time_us() - z < 200) ; came[0].n = came[1].n = 0; }
		break; }
	case 9: /* fallthrough: the second unit, which brings only the numbers */
	case 6: { /* {patches down, across, unit, units}, patches, the eye's weights in two pieces, room; out: rows of the language model, times */
		static eye *E; static const s8 *px; static s32 *rows; const int u = p[2], k = p[3];
		if (!u) {
			const struct eye_head *h = a[2].buf.pv; u64 *q = a[6].buf.pv; q[0] = HAP_perf_get_time_us(); lonely = 0; px = a[1].buf.pv; rows = a[5].buf.pv; E = eye_open(a[4].buf.pv, h, a[3].buf.pv, p[0], p[1], k);
			ends[0] = (const u8 *)h + h->at[EYE_CUT]; ends[1] = (const u8 *)a[3].buf.pv + (h->end - h->at[EYE_CUT]); nends = 2; tables((const s16 *)(E->f + h->at[3]), (const s16 *)(E->f + h->at[5]));
		}
		if (k > 1) { meet(u); if (lonely) { r = -4; came[0].n = came[1].n = 0; break; } }
		eye_look(E, px, rows, u);
		if (k > 1) meet(u);
		if (!u) { if (lonely) r = -4; ((u64 *)a[6].buf.pv)[1] = HAP_perf_get_time_us(); for (int j_ = 0; j_ < 8; j_++) { ((u32 *)a[6].buf.pv)[4 + j_] = (u32)(dstage_t[j_] / 1190000); dstage_t[j_] = 0; } /* eye stages, ms */ u64 z = HAP_perf_get_time_us(); while (k > 1 && HAP_perf_get_time_us() - z < 200) ; came[0].n = came[1].n = 0; }
		break; }
	default: r = -1;
	}
	qurt_hvx_unlock();
	return r;
}
