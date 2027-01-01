/* SPDX-License-Identifier: GPL-3.0-or-later */
/* hear_skel.c: hearing on the DSP: ../speech/hear.c with the vector operations of ops_hvx.h */
#include "../speech/ops.c"
#pragma clang diagnostic ignored "-Wunused-function"
#define pack8 v_pack8
#define matmul_p8 v_matmul_p8
#include "ops_hvx.h"
#undef soon
#define soon(p, n) l2f(p, n)
#define maxabs_s16 v_maxabs_s16
#define quant_s16_s8 v_quant_s16_s8
#define rest_s16_s8 v_rest_s16_s8
#define requant_s32_s16 v_requant_s32_s16
#define requant_add_s32 v_requant_add_s32
#define layernorm_s16 v_layernorm_s16
#define swish_s16 v_swish_s16
#define glu_s16 v_glu_s16
#define softmax_s32 v_softmax_s32
#define dwconv_s16 v_dwconv_s16
#define conv0_s16 v_conv0_s16
#define add_s16 v_add_s16
#define relu_s16 v_relu_s16
#define pack_k_u8 v_pack_k_u8
#define maxabs_cols_s16 v_maxabs_cols_s16
#define pack_v_u8 v_pack_v
#define norm_s16 v_norm_s16
#define fft256_s32 v_fft256_s32
#define split_s32 v_split_s32
#define mel_s32 v_mel_s32
typedef unsigned long long u64;
extern int qurt_hvx_lock(int), qurt_hvx_unlock(void);
extern u64 HAP_perf_get_time_us(void);
#include "../speech/hear.c"

typedef union { struct { void *pv; u32 nLen; } buf; u64 h64; } remote_arg;
extern int HAP_power_request(int, int, int);
u64 stt_clock(void) { return 0; }

/* 1: {}, weights -> bytes of work memory.  2: {samples, the language's two letters, unit}, weights, work, sound -> text, {length, microseconds, how sure (float)}:
 * two units may be at it at once, each with its own work memory */
__attribute__((visibility("default"))) int hear_skel_invoke(u32 sc, remote_arg *a)
{
	static stt T[2]; stt *const S = T + (a[0].buf.nLen >= 12 ? ((u32 *)a[0].buf.pv)[2] & 1 : 0);
	if ((sc >> 24 & 31) == 1) { *(u32 *)a[2].buf.pv = stt_plan(S, a[1].buf.pv, 0); return HAP_power_request(100, 100, 100); }
	if (qurt_hvx_lock(1)) return -2;
	const u64 t = HAP_perf_get_time_us(); u32 *o = a[5].buf.pv;
	stt_plan(S, a[1].buf.pv, a[2].buf.pv); stt_only(S, (const char *)a[0].buf.pv + 4);
	o[0] = stt_run(S, a[3].buf.pv, *(u32 *)a[0].buf.pv, 1, a[4].buf.pv, a[4].buf.nLen);
	o[1] = HAP_perf_get_time_us() - t; o[2] = i_of(S->sure);
	qurt_hvx_unlock();
	return 0;
}
