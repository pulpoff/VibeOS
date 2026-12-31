/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdint.h>
#include <arm_neon.h>
typedef int8_t s8; typedef uint8_t u8; typedef int16_t s16; typedef int32_t s32; typedef int32_t V __attribute__((vector_size(128), may_alias));
/* what the kernel computes, in C: the sums of eight rows over n pairs of groups */
extern void touched(const void *p, unsigned n);
void q4_kern8(const s8 *a, const u8 *w, const V *c, const V *e, const V *s, const V *ctl, V *S, int n)
{
	touched(w, n * 1024 + 128); touched(a, n * 512 + 32); (void)ctl;
	for (int r = 0; r < 8; r++) { s32 *o = (s32 *)(S + r);
		for (int p = 0; p < n; p++) for (int g = 0; g < 2; g++) { const u8 *q = w + p * 1024 + g * 512; const s8 *x = a + p * 512 + g * 256 + 4 * r; s32 first = g ? ((const s32 *)(c + p * 8 + r))[0] : ((const s32 *)(e + p))[r];
			for (int k = 0; k < 32; k += 4) { int32x4_t t = vdupq_n_s32(first); for (int v = 0; v < 4; v++) { uint8x16_t u = vld1q_u8(q + v * 128 + 4 * k); int8x16_t l = vreinterpretq_s8_s32(vld1q_dup_s32((const s32 *)(x + v * 64))), h = vreinterpretq_s8_s32(vld1q_dup_s32((const s32 *)(x + v * 64 + 32))); t = vdotq_s32(vdotq_s32(t, vreinterpretq_s8_u8(vandq_u8(u, vdupq_n_u8(15))), l), vreinterpretq_s8_u8(vshrq_n_u8(u, 4)), h); }
				int16x8_t z = vld1q_s16((const s16 *)(s + p) + 2 * k); int32x4_t f = g ? vshrq_n_s32(vreinterpretq_s32_s16(z), 16) : vshrq_n_s32(vshlq_n_s32(vreinterpretq_s32_s16(z), 16), 16); vst1q_s32(o + k, vmlaq_s32(vld1q_s32(o + k), t, f)); } } }
}
