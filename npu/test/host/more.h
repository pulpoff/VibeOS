/* SPDX-License-Identifier: GPL-3.0-or-later */
/* the instructions llm_hvx.h uses beyond the first set; semantics from the HVX v65 manual */
#pragma once
OP1(Q6_Vh_vdeal_Vh, 32, (d.h[i] = a.h[2 * i], d.h[i + 32] = a.h[2 * i + 1])) OP2(Q6_Vh_vshuffe_VhVh, 32, (d.h[2 * i] = b.h[2 * i], d.h[2 * i + 1] = a.h[2 * i]))
OPR(Q6_Vub_vlsr_VubR, 128, d.ub[i] = a.ub[i] >> (R & 7)) OPR(Q6_Vuh_vlsr_VuhR, 64, d.uh[i] = a.uh[i] >> (R & 15)) OP1(Q6_Vw_vabs_Vw_sat, 32, d.w[i] = a.w[i] == INT32_MIN ? INT32_MAX : a.w[i] < 0 ? -a.w[i] : a.w[i])
OPR(Q6_Vh_vdmpy_VubRb, 64, d.h[i] = (int16_t)(a.ub[2 * i] * (int8_t)(R >> (16 * (i & 1))) + a.ub[2 * i + 1] * (int8_t)(R >> (16 * (i & 1) + 8)))) OPR(Q6_Vw_vdmpy_VhRb, 32, d.w[i] = a.h[2 * i] * (int8_t)(R >> (16 * (i & 1))) + a.h[2 * i + 1] * (int8_t)(R >> (16 * (i & 1) + 8)))
F_ VV_ Q6_Vh_vasr_VwVwR_rnd_sat(VV_ u, VV_ v, int R) { hv_ a = { u }, b = { v }, d; int s = R & 15; int64_t r = s ? 1ll << (s - 1) : 0; for (int i = 0; i < 32; i++) { d.h[2 * i] = S16_((b.w[i] + r) >> s); d.h[2 * i + 1] = S16_((a.w[i] + r) >> s); } return d.v; }
#define U16_(x) ((x) > 65535u ? 65535 : (uint16_t)(x))
F_ VV_ Q6_Vuh_vasr_VuwVuwR_sat(VV_ u, VV_ v, int R) { hv_ a = { u }, b = { v }, d; for (int i = 0; i < 32; i++) { d.uh[2 * i] = U16_(b.uw[i] >> (R & 15)); d.uh[2 * i + 1] = U16_(a.uw[i] >> (R & 15)); } return d.v; }
OP2(Q6_Vuh_vsat_VuwVuw, 32, (d.uh[2 * i] = U16_(b.uw[i]), d.uh[2 * i + 1] = U16_(a.uw[i])))
OP2(Q6_Vw_vdmpy_VhVh_sat, 32, d.w[i] = S32_((int64_t)a.h[2 * i] * b.h[2 * i] + (int64_t)a.h[2 * i + 1] * b.h[2 * i + 1]))
F_ VV_ Q6_Vw_vdmpyacc_VwVhVh_sat(VV_ x, VV_ y, VV_ z) { hv_ s = { x }, a = { y }, b = { z }, d; for (int i = 0; i < 32; i++) d.w[i] = S32_((int64_t)s.w[i] + (int64_t)a.h[2 * i] * b.h[2 * i] + (int64_t)a.h[2 * i + 1] * b.h[2 * i + 1]); return d.v; }
F_ VV_ Q6_Vw_vrmpyacc_VwVubRb(VV_ x, VV_ y, int R) { hv_ s = { x }, a = { y }, d; for (int i = 0; i < 32; i++) { d.w[i] = s.w[i]; for (int j = 0; j < 4; j++) d.w[i] += a.ub[4 * i + j] * (int8_t)(R >> (8 * j)); } return d.v; }
F_ VV_ Q6_Vw_vrmpyacc_VwVubVb(VV_ x, VV_ y, VV_ z) { hv_ s = { x }, a = { y }, b = { z }, d; for (int i = 0; i < 32; i++) { d.w[i] = s.w[i]; for (int j = 0; j < 4; j++) d.w[i] += a.ub[4 * i + j] * b.b[4 * i + j]; } return d.v; }
F_ VV_ Q6_Vw_vrmpy_VubVb(VV_ y, VV_ z) { VV_ o = { 0 }; return Q6_Vw_vrmpyacc_VwVubVb(o, y, z); }
#define PAIR2(name, expr) F_ HVX_VectorPair name(HVX_VectorPair x, HVX_VectorPair y) { hp_ a = { x }, b = { y }, d; for (int i = 0; i < PN_; i++) expr; return d.p; }
#define PN_ 128
PAIR2(Q6_Wh_vadd_WhWh_sat, d.h[i] = S16_(a.h[i] + b.h[i]))
#undef PN_
#define PN_ 64
PAIR2(Q6_Ww_vadd_WwWw, d.w[i] = (int32_t)((uint32_t)a.w[i] + (uint32_t)b.w[i])) PAIR2(Q6_Ww_vsub_WwWw, d.w[i] = (int32_t)((uint32_t)a.w[i] - (uint32_t)b.w[i]))
F_ HVX_VectorPair Q6_Wh_vlut16_VbVhR_nomatch(VV_ x, VV_ t, int R) { hv_ a = { x }, b = { t }; hp_ d; int odd = R >> 1 & 1, up = (R & 1) * 32; for (int i = 0; i < 64; i++) { d.h[i] = b.h[2 * (a.ub[2 * i] & 15) + up + odd]; d.h[64 + i] = b.h[2 * (a.ub[2 * i + 1] & 15) + up + odd]; } return d.p; }
F_ HVX_VectorPair Q6_Wuw_vmpy_VuhRuh(VV_ x, int R) { hv_ a = { x }; hp_ d; for (int i = 0; i < 32; i++) { d.w[i] = (int32_t)((uint32_t)a.uh[2 * i] * (uint16_t)R); d.w[32 + i] = (int32_t)((uint32_t)a.uh[2 * i + 1] * (uint16_t)((uint32_t)R >> 16)); } return d.p; }
F_ HVX_VectorPair Q6_Wuw_vmpy_VuhVuh(VV_ x, VV_ y) { hv_ a = { x }, b = { y }; hp_ d; for (int i = 0; i < 32; i++) { d.w[i] = (int32_t)((uint32_t)a.uh[2 * i] * b.uh[2 * i]); d.w[32 + i] = (int32_t)((uint32_t)a.uh[2 * i + 1] * b.uh[2 * i + 1]); } return d.p; }
F_ HVX_VectorPair Q6_Wuw_vunpack_Vuh(VV_ x) { hv_ a = { x }; hp_ d; for (int i = 0; i < 64; i++) d.w[i] = a.uh[i]; return d.p; }
F_ HVX_VectorPair Q6_Ww_vmpy_VhRh(VV_ x, int R) { hv_ a = { x }; hp_ d; for (int i = 0; i < 32; i++) { d.w[i] = a.h[2 * i] * (int16_t)R; d.w[32 + i] = a.h[2 * i + 1] * (int16_t)(R >> 16); } return d.p; }
F_ HVX_VectorPair Q6_Ww_vmpy_VhVuh(VV_ x, VV_ y) { hv_ a = { x }, b = { y }; hp_ d; for (int i = 0; i < 32; i++) { d.w[i] = a.h[2 * i] * b.uh[2 * i]; d.w[32 + i] = a.h[2 * i + 1] * b.uh[2 * i + 1]; } return d.p; }
