/* SPDX-License-Identifier: GPL-3.0-or-later */
/* say_skel.c: speaking on the DSP: ../speech/say.c with the vector operations of ops_hvx.h.  The voice and the work memory are the caller's, and the
 * whole state lies in the work memory: it may be mapped at a new address for every call. */
#include "../speech/ops.c"
#pragma clang diagnostic ignored "-Wunused-function"
void *memmove(void *, const void *, size_t);
#define pack8 v_pack8
#define matmul_p8 v_matmul_p8
#include "ops_hvx.h"
typedef unsigned long long u64;
typedef union { struct { void *pv; u32 nLen; } buf; u64 h64; } remote_arg;
extern int qurt_hvx_lock(int), qurt_hvx_unlock(void);
extern u64 HAP_perf_get_pcycles(void), HAP_perf_get_time_us(void);
extern int HAP_power_request(int, int, int);

/* rows of 128 or 192 numbers: 2^k or 3 x 2^k, a multiple of 64; otherwise as in ops_hvx.h */
static void n_layernorm_s16(const s16 *x, int n, const s16 *g, const s32 *b, float eps, int sh, s16 *y)
{
	V s = Q6_V_vzero(), hi = s, lo = s, m, low = SPW(32767), rr; int r, t, lg = __builtin_ctz(n), three = n >> lg == 3; s32 mean;
	for (int i = 0; i < n; i += 64) s = Q6_Vw_vdmpyacc_VwVhRb(s, LD(x + i), 0x01010101);
	mean = (sumw(s) + n / 2) >> lg; if (three) mean = (mean * 10923 + 16384) >> 15;
	m = SPH(mean);
	for (int i = 0; i < n; i += 64) {
		V d = Q6_Vh_vsub_VhVh_sat(LD(x + i), m); W p = Q6_Ww_vmpy_VhVh(d, d);
		hi = Q6_Vw_vadd_VwVw(hi, Q6_Vw_vadd_VwVw(Q6_Vw_vasr_VwR(LO(p), 15), Q6_Vw_vasr_VwR(HI(p), 15)));
		lo = Q6_Vw_vadd_VwVw(lo, Q6_Vw_vadd_VwVw(Q6_V_vand_VV(LO(p), low), Q6_V_vand_VV(HI(p), low)));
	}
	t = split15(1024 * rsqrt(((float)sumw(hi) * 32768 + (float)sumw(lo)) * (f_of((127 - lg) << 23) * (three ? 1 / 3.f : 1)) + eps), &r);
	rr = SPH(r);
	for (int i = 0; i < n; i += 64) {
		W p = Q6_Ww_vmpy_VhVh(Q6_Vh_vsub_VhVh_sat(LD(x + i), m), rr), o = deal2(b + i);
		V u = Q6_Vh_vsat_VwVw(rshw(HI(p), t), rshw(LO(p), t));
		p = Q6_Ww_vmpy_VhVh(u, LD(g + i));
		ST(y + i, Q6_Vh_vsat_VwVw(Q6_Vw_vadd_VwVw(rshw(HI(p), sh), HI(o)), Q6_Vw_vadd_VwVw(rshw(LO(p), sh), LO(o))));
	}
}
/* four heads of 24 pairs, each pair (a, b) turned by (c, d): (a c - b d, a d + b c) / 2 */
static void v_turn(s16 *x, const s16 *cs)
{
	V r = LD(cs), h = SPW(32768);
	for (int i = 0; i < 4; i++, x += 48) {
		V v = LD(x), s = Q6_V_vor_VV(Q6_Vw_vasl_VwR(v, 16), Q6_Vuw_vlsr_VuwR(v, 16)); W p = Q6_Ww_vmpy_VhVh(v, r), q = Q6_Ww_vmpy_VhVh(s, r);
		stn(x, Q6_Vh_vshuffo_VhVh(Q6_Vw_vadd_VwVw(Q6_Vw_vadd_VwVw(HI(q), LO(q)), h), Q6_Vw_vadd_VwVw(Q6_Vw_vsub_VwVw(LO(p), HI(p)), h)), 96);
	}
}
#define maxabs_s16 v_maxabs_s16
#define quant_s16_s8 v_quant_s16_s8
#define rest_s16_s8 v_rest_s16_s8
#define requant_s32_s16 v_requant_s32_s16
#define requant_add_s32 v_requant_add_s32
#define layernorm_s16 n_layernorm_s16
#define swish_s16 v_swish_s16
#define softmax_s32 v_softmax_s32
#define dwconv_s16 v_dwconv_s16
#define add_s16 v_add_s16
#define pack_k_u8 v_pack_k_u8
#define maxabs_cols_s16 v_maxabs_cols_s16
#define pack_v_u8 v_pack_v
#define TURN 1
#define turn v_turn
#define PULL __attribute__((noinline))
#include "../speech/say.c"

/* 0: {frames} -> {work bytes}; also asks for the clock
 * 1: {frames}, voice, work -> {1 if the voice file is good}: makes the tables, once
 * 2: {tokens, voice, speed, pitch shift (floats)}, ids s16 [], stress u8 [], voice, work, {samples wanted, gain} -> {us, cycles, frames, longest slice in us, samples made}, pcm: the network,
 *    and the first of the sound
 * 3: {samples wanted, gain (float)}, voice, work -> {us, cycles, samples made}, pcm: the sound, any number of frames a call.  It is made without the vector
 *    units (test/scalar.sh looks that none of their instructions is in there): the language model keeps both, and nobody waits for it */
__attribute__((visibility("default"))) int say_skel_invoke(u32 sc, remote_arg *a)
{
	u32 *p = a[0].buf.pv, *o, n = 0, worst = 0; int ok; const float *f = a[0].buf.pv; struct tts *t; u64 us, pc, s;
	switch (sc >> 24 & 31) {
	case 0: *(u32 *)a[1].buf.pv = tts_size(p[0]); return HAP_power_request(100, 100, 100);
	case 1: if (a[2].buf.nLen < tts_size(p[0])) return -5; *(u32 *)a[3].buf.pv = !!tts_open(a[1].buf.pv, ((const u32 *)a[1].buf.pv)[1], a[2].buf.pv, p[0]); return 0;
	case 2:
		t = a[4].buf.pv; o = a[6].buf.pv; tts_move(t, a[3].buf.pv);
		if (qurt_hvx_lock(1)) return -2;
		s = us = HAP_perf_get_time_us(); pc = HAP_perf_get_pcycles();
		if ((ok = tts_start(t, a[1].buf.pv, a[2].buf.pv, p[0], p[1], f[2], f[3])))
			while (tts_step(t)) { u64 e = HAP_perf_get_time_us(); if (e - s > worst) worst = e - s; s = e; }
		o[0] = HAP_perf_get_time_us() - us; o[1] = HAP_perf_get_pcycles() - pc; o[2] = ok ? tts_frames(t) : 0; o[3] = worst;
		qurt_hvx_unlock();
		for (const u32 *g = a[5].buf.pv; ok && n < g[0] && tts_pull(t, (s16 *)a[7].buf.pv + n, ((const float *)g)[1]); ) n += TTS_FRAME;
		o[4] = n;
		return 0;
	case 3:
		t = a[2].buf.pv; o = a[3].buf.pv; tts_move(t, a[1].buf.pv);
		us = HAP_perf_get_time_us(); pc = HAP_perf_get_pcycles();
		while (n + TTS_FRAME <= p[0] && n + TTS_FRAME <= a[4].buf.nLen / 2 && tts_pull(t, (s16 *)a[4].buf.pv + n, f[1])) n += TTS_FRAME;
		o[0] = HAP_perf_get_time_us() - us; o[1] = HAP_perf_get_pcycles() - pc; o[2] = n;
		return 0;
	}
	return -4;
}
