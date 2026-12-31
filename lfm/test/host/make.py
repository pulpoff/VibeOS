# the DSP's sources for the Mac: only what a Mac cannot assemble is changed
import re
import os; h=os.path.dirname(os.path.abspath(__file__))+'/'; b=h+'../../'; o=h+'gen/'; os.makedirs(o,exist_ok=True)
s=open(b+'dsp/ops_hvx.h').read()
s=re.sub(r'static inline void l2f\(.*?\n','extern void fetched(const void *p, unsigned n);\nstatic inline void l2f(const void *p, u32 bytes) { fetched(p, bytes); }\n',s,1)
i=s.index('static void kern8('); j=s.index('/* acc[m rounded up'); s=s[:i]+'static void kern8(const s8 *a, const u8 *b, s32 *c, u32 k) { for (int i = 0; i < 256; i++) c[i] = 0; for (u32 j = 0; j < k / 4; j++, a += 32, b += 128) for (int r = 0; r < 8; r++) for (int o = 0; o < 32; o++) for (int i = 0; i < 4; i++) c[r * 32 + o] += b[o * 4 + i] * a[r * 4 + i]; }\n'+s[j:]
s=s.replace('int off = (int)a & 127; V *p = (V *)((int)a & ~127); Q r;\n	if','memcpy(a, &v, n); return; int off = 0; V *p = 0; Q r;\n	if')
open(o+'ops_hvx.h','w').write(s)
s=open(b+'dsp/llm_hvx.h').read(); s=re.sub(r'asm volatile\("(barrier|pause\(#8\))"[^;]*;',lambda m:'__sync_synchronize();',s); open(o+'llm_hvx.h','w').write(s)
open(o+'q4_kern8.h','w').write('''/* what the kernel computes, in C: the sums of eight rows over n pairs of groups */
extern void touched(const void *p, unsigned n);
static void q4_kern8(const s8 *a, const u8 *w, const V *c, const V *e, const V *s, const V *ctl, V *S, int n)
{
	touched(w, n * 1024 + 128); touched(a, n * 512 + 32); (void)ctl;
	for (int r = 0; r < 8; r++) { s32 *o = (s32 *)(S + r);
		for (int p = 0; p < n; p++) for (int g = 0; g < 2; g++) { const u8 *q = w + p * 1024 + g * 512; const s8 *x = a + p * 512 + g * 256 + 4 * r; s32 first = g ? ((const s32 *)(c + p * 8 + r))[0] : ((const s32 *)(e + p))[r];
			for (int k = 0; k < 32; k += 4) { int32x4_t t = vdupq_n_s32(first); for (int v = 0; v < 4; v++) { uint8x16_t u = vld1q_u8(q + v * 128 + 4 * k); int8x16_t l = vreinterpretq_s8_s32(vld1q_dup_s32((const s32 *)(x + v * 64))), h = vreinterpretq_s8_s32(vld1q_dup_s32((const s32 *)(x + v * 64 + 32))); t = vdotq_s32(vdotq_s32(t, vreinterpretq_s8_u8(vandq_u8(u, vdupq_n_u8(15))), l), vreinterpretq_s8_u8(vshrq_n_u8(u, 4)), h); }
				int16x8_t z = vld1q_s16((const s16 *)(s + p) + 2 * k); int32x4_t f = g ? vshrq_n_s32(vreinterpretq_s32_s16(z), 16) : vshrq_n_s32(vshlq_n_s32(vreinterpretq_s32_s16(z), 16), 16); vst1q_s32(o + k, vmlaq_s32(vld1q_s32(o + k), t, f)); } } }
}
''')
s=open(b+'dsp/llm_skel.c').read()
s=s.replace('#include "../engine/ops.c"','#include <arm_neon.h>\n#include "../engine/ops.c"\n#include "hvx_hexagon_protos.h"\n#include "more.h"',1)
s=s.replace("void *memset(void *d, int c, size_t n) { u8 *p = d; while (n--) *p++ = c; return d; }","")
s=re.sub(r'#define (SHOW|LOOK)\(p\).*','#define \\1(p) (void)0',s); s=re.sub(r'qurt_mem_cache_clean\(\(u32\)[^;\n]*;','(void)0;',s); s=s.replace("(s32)&llm_skel_invoke","0")
open(o+'llm_skel.c','w').write(s)
P=open(o+'llm_hvx.h').read(); P=re.sub(r'qurt_mem_cache_clean\(\(u32\)[^;]*;','(void)0;',P); open(o+'llm_hvx.h','w').write(P)
