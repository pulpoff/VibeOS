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
#define first_look v_first_look
#define STAGES
#define SYNC(m, u) { if ((m)->k == 2) meet(u); }
#define SYNC_ALL(m, u) { if ((m)->units == 2) meet(u); }
#define NEAR(p, n) l2f(p, n);
#define SOON(p, n) if (!u) l2f(p, n);
static void v_copy(u8 *to, const u8 *from, size_t n) { for (; n >= 128; n -= 128, to += 128, from += 128) ST(to, LD(from)); while (n--) *to++ = *from++; }
#define COPY v_copy
#ifndef CHUNK
#define CHUNK 16
#endif
#include "../engine/optest.c"
#define rnd rnd_
#include "../engine/llm.c"
typedef union { struct { void *pv; u32 nLen; } buf; u64 h64; } remote_arg;
extern int qurt_hvx_lock(int), qurt_hvx_unlock(void); extern u64 HAP_perf_get_pcycles(void), HAP_perf_get_time_us(void); extern int HAP_power_request(int, int, int);
/* asks for GB/s of memory traffic all the time: Hexagon SDK, HAP_power.h, "mips and bus bandwidth" request */
extern int HAP_power_set(void *, void *);
extern int qurt_mem_cache_clean(u32 addr, u32 size, int op, int type);	/* so that the CPU sees each word when it is written, and we see its stop sign */
#define SHOW(p) qurt_mem_cache_clean((u32)(p) & ~31u, 32, 0, 1)
#define LOOK(p) qurt_mem_cache_clean((u32)(p) & ~31u, 32, 1, 1)
static int vote(u32 gb)
{
	static struct { u32 type, pad; u8 set_mips; u32 per_thread, total; u8 set_bw; u64 bytes; u16 percent; u8 set_latency; s32 latency; u32 more[16]; } q __attribute__((aligned(8)));
	q.type = 1; q.set_bw = 1; q.bytes = gb * 1000000000ull; q.percent = gb ? 100 : 0;
	return HAP_power_set((void *)&q, &q);
}
void *memset(void *d, int c, size_t n) { u8 *p = d; while (n--) *p++ = c; return d; }

extern void *HAP_request_VTCM(unsigned, unsigned); extern int HAP_release_VTCM(void *);
static volatile int own_ready;
/* 1: check the operations {out words}. 2: panel speed {rows, K, panels, loops} over the weights -> {us, pcycles}. 3: tokens */
__attribute__((visibility("default"))) int llm_skel_invoke(u32 sc, remote_arg *a)
{
	u32 *p = a[0].buf.pv; int i, r = 0;
	HAP_power_request(100, 100, 100);
	if (qurt_hvx_lock(1)) return -2;
	if (own == &own_ram) { static volatile int asked; if (!asked) { asked = 1; void *v = HAP_request_VTCM(sizeof(own_t), 1); if (v) own = v; own_ready = v ? 1 : -1; } }
	switch (sc >> 24 & 31) {
	case 1: for (i = 0; op_name[i]; i++) ((u32 *)a[2].buf.pv)[i] = op_check(i, a[1].buf.pv); break;
	case 2: { /* {rows, inputs, panels, loops, unit, units, variant} */
		static u8 *W0; static s8 *X0; u8 *w = a[2].buf.pv; int K = p[1], B = PANEL_BYTES(K), u = p[4], k = p[5]; u64 *o = a[3].buf.pv; s8 *x = a[1].buf.pv; s32 *g = (s32 *)(x + 32 * 8192), *out = g + 32 * 256; (void)B;
		if (!u) { nends = 0; variant = p[6]; lonely = 0; W0 = w; X0 = x; } if (k > 1) { meet(u); w = W0; x = X0; g = (s32 *)(x + 32 * 8192); out = g + 32 * 256; } sum_calls += !u; if (k > 1) meet(u);
		o[0] = HAP_perf_get_time_us(); o[1] = HAP_perf_get_pcycles();
		for (u32 l = 0; l < p[3]; l++) for (u32 c = 0; c < p[2]; c += 4) { panels_q4(x, g, p[0], K, w + c * B, 128, out, 128, u, k); if (k > 1) meet(u); }
		o[0] = HAP_perf_get_time_us() - o[0]; o[1] = lonely | (own_ready > 0 ? 256 : 0); if (!u) { u64 z = HAP_perf_get_time_us(); while (k > 1 && HAP_perf_get_time_us() - z < 200) ; came[0].n = came[1].n = 0; } break; }
	case 5: /* fallthrough: the same with p[4]: 1 = start from the kept text, 2 = keep the text after the prompt, 3 = both; p[5] = where in the work buffer */
	case 3: { /* {tokens in, most out, end token, context, state, where, unit, units}, tokens, work, pieces of the weights; out: tokens as they come (count first), times */
		
		static struct weights w; static volatile int halt; static int passes; static llm *M; static s32 *O; int np = p[6] ? 0 : (sc >> 16 & 255) - 3 - p[12]; s32 *t = a[1].buf.pv, *o = p[6] ? 0 : a[3 + np + p[12]].buf.pv; u64 *q = p[6] ? 0 : a[4 + np + p[12]].buf.pv;	/* unit 1 brings only the tokens and works with unit 0's addresses */ int n = p[0], c, u = p[6], k = p[7]; trace[u] = 0; if (!u) O = o; u8 *keep = u ? 0 : (u8 *)a[2].buf.pv + p[5];
		if (!u) {
			u32 from[PIECES + 1]; w.n = np; for (i = 0; i < np; i++) w.p[i] = a[3 + i].buf.pv;
			llm_cut((const void *)w.p[0], from); for (i = 0; i < np; i++) w.from[i] = from[i], ends[i] = w.p[i] + (from[i + 1] - from[i]); nends = np;
			halt = 0; passes = 0; q[0] = HAP_perf_get_time_us(); lonely = 0; M = p[4] & 1 ? llm_attach(a[2].buf.pv, &w, p[3]) : llm_init(a[2].buf.pv, &w, p[3]); if (p[4] & 1) llm_load(M, keep);
			M->units = k; M->k = k; llm_signs(M, p[12] ? a[3 + np].buf.pv : 0); q[1] = HAP_perf_get_time_us();
		}
		if (k > 1) { meet(u); if (lonely) { r = -4; came[0].n = came[1].n = 0; break; } o = O; }
		for (i = 0; i < n; i += c) { c = n - i < CHUNK ? n - i : CHUNK; if (!llm_forward(M, t + i, 0, c, i + c == n && !(p[4] & 2), u)) { r = -3; break; } if (!u) llm_commit(M, 0, c); }
		if (!u) { q[2] = HAP_perf_get_time_us(); for (i = 0; i < 8; i++) q[12 + i] = stage_t[i], stage_t[i] = 0; o[1] = p[9] ? llm_best_unless(M, (n - 1) % CHUNK, p[9], (float)(s32)p[8] * 0.01f) : llm_best(M, (n - 1) % CHUNK); SHOW(o + 1); }
		if (p[4] & 2) { if (!u) { llm_save(M, keep); o[0] = llm_state(M); qurt_mem_cache_clean((u32)keep, o[0], 0, 1); q[3] = q[2]; } }
		else if (!r) {
			if (k > 1) meet(u);
			/* What the program knows of an action's text (brackets, names of fields, a time read out of the user's words) is laid down
			 * behind the last token, and one pass checks all of it.  A rule: {length of its sign, of its text, first and last forced
			 * place, sign, text}.  The model's own word counts at the first difference, except in the forced places. */
			static s32 row[16]; static volatile int rows, over; static const s32 *rule; const s32 *rules = t + p[0]; int nr = p[10], inside = 0;
			if (!u) over = 0;
			for (i = 1;;) {
				if (!u) {
					over = halt || i >= (int)p[1] || o[i] == (int)p[2]; rows = 1; row[0] = o[i]; rule = 0; inside |= o[i] == (s32)p[9];
					if (inside && !over) { const s32 *z = rules; for (int k_ = 0; k_ < nr && !rule; k_++, z += 4 + z[0] + z[1]) { int h = z[0]; if (h > i) continue; while (h && z[4 + h - 1] == o[i - z[0] + h]) h--; if (!h) rule = z; } }
					if (rule) { int d = rule[1]; if (d > 15) d = 15; if (i + d + 1 >= (int)p[1]) d = 0; for (int k_ = 0; k_ < d; k_++) row[1 + k_] = rule[4 + rule[0] + k_]; rows = 1 + d; }
				}
				if (k > 1) meet(u);
				if (over) break;
				if (!llm_forward(M, row, 0, rows, 2, u)) { over = 1; if (k > 1) meet(u); break; }
				if (!u) {
					int a_ = 0; while (a_ < rows - 1 && row[1 + a_] != (int)p[2] && (llm_best(M, a_) == row[1 + a_] || (a_ >= rule[2] && a_ < rule[3]))) a_++;	/* the end mark is never passed: it comes out as the last word */
					llm_commit(M, 0, 1 + a_); for (int k_ = 0; k_ < a_; k_++) { o[i + 1 + k_] = row[1 + k_]; SHOW(o + i + 1 + k_); } o[i + 1 + a_] = llm_best(M, a_); SHOW(o + i + 1 + a_); i += 1 + a_; passes++;
					LOOK(o + 16000); halt = o[16000] == 1;
				}
				if (k > 1) meet(u);
			}
			if (!u) { q[3] = 0; q[17] = (u64)(s32)((llm_lead + 100) * 100); q[19] = passes; o[0] = i; q[3] = HAP_perf_get_time_us(); for (i = 0; i < 8; i++) q[4 + i] = stage_t[i]; }
		}
		if (k > 1) { meet(u); if (u) { } }
		if (!u)
		if (lonely) r = -4;
		if (!u) { u64 z = HAP_perf_get_time_us(); while (k > 1 && HAP_perf_get_time_us() - z < 200) ; came[0].n = came[1].n = 0; }
		break; }
	case 4: { /* {step, places, rounds}: one vector at every place, again and again: the price of an address, not of the data */
		const u8 *w = a[1].buf.pv; u64 *o = a[2].buf.pv; V x = Q6_V_vzero(); for (int warm = 0; warm < 2; warm++) { o[0] = HAP_perf_get_pcycles();
		for (u32 l = 0; l < (warm ? p[2] : 1); l++) { const u8 *q = w; for (u32 c = 0; c < p[1]; c++, q += p[0]) x = Q6_V_vxor_VV(x, *(const volatile V *)q); } o[0] = HAP_perf_get_pcycles() - o[0]; }
		o[1] = Q6_R_vextract_VR(x, 0); break; }
	default: r = -1;
	}
	qurt_hvx_unlock();
	return r;
}
