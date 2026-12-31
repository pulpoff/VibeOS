/* SPDX-License-Identifier: GPL-3.0-or-later */
/* hvx_hexagon_protos.h for the Mac: the HVX v65 instructions that ops_hvx.h and tts_skel.c use, written in plain C after
 * the instruction manual, to test the logic of the vector code. Slow. Not a processor model: only values, no timing. */
#pragma once
#include <stdint.h>
#include <string.h>
typedef int32_t HVX_Vector __attribute__((vector_size(128), may_alias));
typedef HVX_Vector HVX_UVector __attribute__((aligned(1)));
typedef int32_t HVX_VectorPair __attribute__((vector_size(256), may_alias));
typedef struct { uint8_t b[128]; } HVX_VectorPred;
typedef union { HVX_Vector v; int8_t b[128]; uint8_t ub[128]; int16_t h[64]; uint16_t uh[64]; int32_t w[32]; uint32_t uw[32]; } hv_;
typedef union { HVX_VectorPair p; HVX_Vector v[2]; int16_t h[128]; int32_t w[64]; } hp_;
#define F_ static inline __attribute__((unused))
#define VV_ HVX_Vector
#define S16_(x) ((x) > 32767 ? 32767 : (x) < -32768 ? -32768 : (x))
#define S32_(x) ((x) > INT32_MAX ? INT32_MAX : (x) < INT32_MIN ? INT32_MIN : (x))
#define OP2(name, n, expr) F_ VV_ name(VV_ x, VV_ y) { hv_ a = { x }, b = { y }, d; for (int i = 0; i < n; i++) expr; return d.v; }
#define OPR(name, n, expr) F_ VV_ name(VV_ x, int R) { hv_ a = { x }, d; for (int i = 0; i < n; i++) expr; return d.v; }
#define OP1(name, n, expr) F_ VV_ name(VV_ x) { hv_ a = { x }, d; for (int i = 0; i < n; i++) expr; return d.v; }
OP2(Q6_V_vand_VV, 32, d.w[i] = a.w[i] & b.w[i]) OP2(Q6_V_vor_VV, 32, d.w[i] = a.w[i] | b.w[i]) OP2(Q6_V_vxor_VV, 32, d.w[i] = a.w[i] ^ b.w[i])
OP2(Q6_Vb_vpacke_VhVh, 64, (d.b[i] = b.b[2 * i], d.b[i + 64] = a.b[2 * i])) OP2(Q6_Vb_vshuffe_VbVb, 64, (d.b[2 * i] = b.b[2 * i], d.b[2 * i + 1] = a.b[2 * i]))
OP2(Q6_Vb_vshuffo_VbVb, 64, (d.b[2 * i] = b.b[2 * i + 1], d.b[2 * i + 1] = a.b[2 * i + 1])) OP2(Q6_Vh_vshuffo_VhVh, 32, (d.h[2 * i] = b.h[2 * i + 1], d.h[2 * i + 1] = a.h[2 * i + 1]))
OP1(Q6_Vh_vabs_Vh_sat, 64, d.h[i] = a.h[i] == -32768 ? 32767 : a.h[i] < 0 ? -a.h[i] : a.h[i]) OP1(Q6_Vh_vshuff_Vh, 32, (d.h[2 * i] = a.h[i], d.h[2 * i + 1] = a.h[i + 32]))
OP1(Q6_Vuw_vcl0_Vuw, 32, d.w[i] = a.uw[i] ? __builtin_clz(a.uw[i]) : 32)
OP2(Q6_Vh_vadd_VhVh, 64, d.h[i] = (int16_t)(a.h[i] + b.h[i])) OP2(Q6_Vh_vadd_VhVh_sat, 64, d.h[i] = S16_(a.h[i] + b.h[i])) OP2(Q6_Vh_vsub_VhVh, 64, d.h[i] = (int16_t)(a.h[i] - b.h[i])) OP2(Q6_Vh_vsub_VhVh_sat, 64, d.h[i] = S16_(a.h[i] - b.h[i]))
OP2(Q6_Vh_vmax_VhVh, 64, d.h[i] = a.h[i] > b.h[i] ? a.h[i] : b.h[i]) OP2(Q6_Vh_vmin_VhVh, 64, d.h[i] = a.h[i] < b.h[i] ? a.h[i] : b.h[i])
OP2(Q6_Vw_vmax_VwVw, 32, d.w[i] = a.w[i] > b.w[i] ? a.w[i] : b.w[i]) OP2(Q6_Vw_vmin_VwVw, 32, d.w[i] = a.w[i] < b.w[i] ? a.w[i] : b.w[i])
OP2(Q6_Vw_vadd_VwVw, 32, d.uw[i] = a.uw[i] + b.uw[i]) OP2(Q6_Vw_vsub_VwVw, 32, d.uw[i] = a.uw[i] - b.uw[i]) OP2(Q6_Vw_vsub_VwVw_sat, 32, d.w[i] = S32_((int64_t)a.w[i] - b.w[i]))
OPR(Q6_Vh_vasl_VhR, 64, d.uh[i] = (uint16_t)(a.uh[i] << (R & 15))) OPR(Q6_Vh_vasr_VhR, 64, d.h[i] = a.h[i] >> (R & 15)) OPR(Q6_Vw_vasl_VwR, 32, d.uw[i] = a.uw[i] << (R & 31)) OPR(Q6_Vw_vasr_VwR, 32, d.w[i] = a.w[i] >> (R & 31))
OPR(Q6_Vuw_vlsr_VuwR, 32, d.uw[i] = a.uw[i] >> (R & 31)) OP2(Q6_Vw_vasl_VwVw, 32, d.uw[i] = a.uw[i] << b.w[i]) OPR(Q6_V_vror_VR, 128, d.b[i] = a.b[(i + R) & 127])
OP2(Q6_Vh_vmpy_VhVh_s1_rnd_sat, 64, { int32_t p = (a.h[i] * b.h[i] + 16384) >> 15; d.h[i] = S16_(p); }) OPR(Q6_Vh_vmpy_VhRh_s1_rnd_sat, 64, { int32_t p = (a.h[i] * (int16_t)(R >> 16 * (i & 1)) + 16384) >> 15; d.h[i] = S16_(p); })
OP2(Q6_Vh_vpack_VwVw_sat, 32, (d.h[i] = S16_(b.w[i]), d.h[i + 32] = S16_(a.w[i]))) OP2(Q6_Vh_vsat_VwVw, 32, (d.h[2 * i] = S16_(b.w[i]), d.h[2 * i + 1] = S16_(a.w[i])))
OP2(Q6_Vw_vmpye_VwVuh, 32, d.w[i] = (int32_t)((int64_t)a.w[i] * b.uh[2 * i] >> 16)) OP2(Q6_Vw_vmpyo_VwVh_s1_rnd_sat, 32, { int64_t p = ((int64_t)a.w[i] * b.h[2 * i + 1] + 16384) >> 15; d.w[i] = S32_(p); })
F_ VV_ Q6_Vw_vmpyoacc_VwVwVh_s1_rnd_sat_shift(VV_ x, VV_ u, VV_ y) { hv_ d = { x }, a = { u }, b = { y }; for (int i = 0; i < 32; i++) { int64_t p = (d.w[i] + (int64_t)a.w[i] * b.h[2 * i + 1] + 16384) >> 15; d.w[i] = S32_(p); } return d.v; }
F_ VV_ Q6_Vw_vdmpyacc_VwVhRb(VV_ x, VV_ y, int R) { hv_ d = { x }, a = { y }; for (int i = 0; i < 32; i++) d.w[i] += a.h[2 * i] * (int8_t)(R >> 16 * (i & 1)) + a.h[2 * i + 1] * (int8_t)(R >> (16 * (i & 1) + 8)); return d.v; }
F_ VV_ Q6_V_vzero(void) { return (VV_){ 0 }; }
F_ VV_ Q6_V_vsplat_R(int R) { hv_ d; for (int i = 0; i < 32; i++) d.w[i] = R; return d.v; }
F_ VV_ Q6_Vh_vsplat_R(int R) { hv_ d; for (int i = 0; i < 64; i++) d.h[i] = (int16_t)R; return d.v; }
F_ int Q6_R_vextract_VR(VV_ x, int R) { hv_ a = { x }; return a.w[(R & 127) >> 2]; }
F_ VV_ Q6_V_lo_W(HVX_VectorPair x) { hp_ a = { x }; return a.v[0]; }
F_ VV_ Q6_V_hi_W(HVX_VectorPair x) { hp_ a = { x }; return a.v[1]; }
F_ HVX_VectorPair Q6_W_vcombine_VV(VV_ hi, VV_ lo) { hp_ d; d.v[0] = lo; d.v[1] = hi; return d.p; }
F_ VV_ Q6_V_vlalign_VVR(VV_ x, VV_ y, int R) { hv_ u = { x }, v = { y }, d; int s = 128 - (R & 127); for (int i = 0; i < 128; i++) d.b[i] = i + s >= 128 ? u.b[i + s - 128] : v.b[i + s]; return d.v; }
F_ HVX_VectorPair shuf_(VV_ x, VV_ y, int R, int up) {
	hv_ v0 = { y }, v1 = { x }; for (int o = up ? 1 : 64; o > 0 && o < 128; o = up ? o << 1 : o >> 1) if (R & o) for (int k = 0; k < 128; k++) if (!(k & o)) { int8_t t = v1.b[k]; v1.b[k] = v0.b[k + o]; v0.b[k + o] = t; }
	return Q6_W_vcombine_VV(v1.v, v0.v);
}
F_ HVX_VectorPair Q6_W_vshuff_VVR(VV_ x, VV_ y, int R) { return shuf_(x, y, R, 1); }
F_ HVX_VectorPair Q6_W_vdeal_VVR(VV_ x, VV_ y, int R) { return shuf_(x, y, R, 0); }
F_ HVX_VectorPair Q6_Wh_vlut16or_WhVbVhR(HVX_VectorPair x, VV_ u, VV_ t, int R) { hp_ d = { x }; hv_ a = { u }, b = { t }; int m = R & 15, o = R >> 1 & 1; for (int i = 0; i < 128; i++) { int j = a.ub[2 * (i & 63) + (i >> 6)]; if (j >> 4 == m) d.h[i] |= b.h[2 * (j & 31) + o]; } return d.p; }
F_ HVX_VectorPair Q6_Wh_vlut16_VbVhR(VV_ u, VV_ t, int R) { return Q6_Wh_vlut16or_WhVbVhR((HVX_VectorPair){ 0 }, u, t, R); }
F_ HVX_VectorPair Q6_Wh_vunpack_Vb(VV_ x) { hv_ a = { x }; hp_ d; for (int i = 0; i < 128; i++) d.h[i] = a.b[i]; return d.p; }
F_ HVX_VectorPair Q6_Ww_vunpack_Vh(VV_ x) { hv_ a = { x }; hp_ d; for (int i = 0; i < 64; i++) d.w[i] = a.h[i]; return d.p; }
F_ HVX_VectorPair Q6_Ww_vmpyacc_WwVhVh(HVX_VectorPair x, VV_ u, VV_ v) { hp_ d = { x }; hv_ a = { u }, b = { v }; for (int i = 0; i < 64; i++) d.w[i] = (int32_t)((uint32_t)d.w[i] + (uint32_t)(a.h[2 * (i & 31) + (i >> 5)] * b.h[2 * (i & 31) + (i >> 5)])); return d.p; }
F_ HVX_VectorPair Q6_Ww_vmpy_VhVh(VV_ u, VV_ v) { return Q6_Ww_vmpyacc_WwVhVh((HVX_VectorPair){ 0 }, u, v); }
F_ HVX_VectorPred Q6_Q_vsetq_R(int R) { HVX_VectorPred q; for (int i = 0; i < 128; i++) q.b[i] = i < (R & 127); return q; }
F_ HVX_VectorPred Q6_Q_vsetq2_R(int R) { HVX_VectorPred q; for (int i = 0; i < 128; i++) q.b[i] = i <= ((R - 1) & 127); return q; }
F_ HVX_VectorPred Q6_Q_or_QQn(HVX_VectorPred x, HVX_VectorPred y) { for (int i = 0; i < 128; i++) x.b[i] |= !y.b[i]; return x; }
F_ VV_ Q6_V_vmux_QVV(HVX_VectorPred q, VV_ x, VV_ y) { hv_ a = { x }, b = { y }; for (int i = 0; i < 128; i++) if (!q.b[i]) a.b[i] = b.b[i]; return a.v; }
F_ void Q6_vmem_QRIV(HVX_VectorPred q, HVX_Vector *p, VV_ x) { hv_ a = { x }; for (int i = 0; i < 128; i++) if (q.b[i]) ((int8_t *)p)[i] = a.b[i]; }
F_ void Q6_vmem_QnRIV(HVX_VectorPred q, HVX_Vector *p, VV_ x) { hv_ a = { x }; for (int i = 0; i < 128; i++) if (!q.b[i]) ((int8_t *)p)[i] = a.b[i]; }
