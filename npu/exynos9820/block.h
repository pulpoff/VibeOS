/* SPDX-License-Identifier: GPL-3.0-or-later */
/* block.h: part of llm.c. A block of up to 256 rows in the order of the NPU: every array is [column][row], so norms, gates and the
 * short convolution are plain vector loops and nothing is transposed. Floats of 32 bits between the products */
#include <arm_neon.h>
#include <math.h>
static float XF[H][ROWS] __attribute__((aligned(64))), YF[H][ROWS] __attribute__((aligned(64)));
static float16_t PF[I][ROWS] __attribute__((aligned(64)));
#define EACH(r) for (int r = 0; r < R; r += 4)

static inline float32x4x4_t result(const struct nl_view *v, const uint8_t *p, const int r, const int parts, const float u)	/* 16 rows from row r on */
{
	const size_t one = (size_t)v->N * v->po;
	float32x4x4_t f;
	int32x4_t w[4];
	for (int q = 0; q < parts; q++, p += one) {
		int16x8_t a, b;
		const int8x16_t lo = vld1q_s8((const int8_t *)p + 2 * r), hi = vld1q_s8((const int8_t *)p + 2 * r + 16);
		a = vreinterpretq_s16_s8(vzip1q_s8(lo, hi)); b = vreinterpretq_s16_s8(vzip2q_s8(lo, hi));

		if (!q) { w[0] = vmovl_s16(vget_low_s16(a)); w[1] = vmovl_high_s16(a); w[2] = vmovl_s16(vget_low_s16(b)); w[3] = vmovl_high_s16(b); }
		else { w[0] = vaddw_s16(w[0], vget_low_s16(a)); w[1] = vaddw_high_s16(w[1], a); w[2] = vaddw_s16(w[2], vget_low_s16(b)); w[3] = vaddw_high_s16(w[3], b); }
	}
	for (int i = 0; i < 4; i++)
		f.val[i] = vmulq_n_f32(vcvtq_f32_s32(w[i]), u);
	return f;
}
static inline void bytes(int8_t *d, float32x4_t a, float32x4_t b, float32x4_t c, float32x4_t e)
{
	vst1q_s8(d, vqmovn_high_s16(vqmovn_s16(vqmovn_high_s32(vqmovn_s32(vcvtnq_s32_f32(a)), vcvtnq_s32_f32(b))), vqmovn_high_s32(vqmovn_s32(vcvtnq_s32_f32(c)), vcvtnq_s32_f32(e))));
}
/* sigmoid(x) = 1 / (1 + 2^t), t = -x log2(e); 2^t from its exponent bits and a polynomial for the rest */
static inline float32x4_t sigmoid4(float32x4_t x)
{
	float32x4_t t = vminq_f32(vmaxq_f32(vmulq_n_f32(x, -1.44269504f), vdupq_n_f32(-30)), vdupq_n_f32(30)), n = vrndmq_f32(t), f = vsubq_f32(t, n);
	float32x4_t p = vfmaq_f32(vdupq_n_f32(0.22606716f), f, vdupq_n_f32(0.07944023f));
	p = vfmaq_f32(vdupq_n_f32(0.69449234f), p, f);
	p = vfmaq_f32(vdupq_n_f32(1.0000026f), p, f);
	p = vreinterpretq_f32_s32(vaddq_s32(vreinterpretq_s32_f32(p), vshlq_n_s32(vcvtq_s32_f32(n), 23)));
	return vdivq_f32(vdupq_n_f32(1), vaddq_f32(p, vdupq_n_f32(1)));
}
static void block_steps(llm *m, float *mx, float *k, int R)	/* mx: largest value of each row -> its step, and what turns values into steps */
{
	for (int r = 0; r < R; r++) { k[r] = mx[r] > 1e-30f ? 127 / mx[r] : 0; if (r < ROWS) m->aunit[r] = mx[r] / 127; }
}
static void block_in(llm *m, uint64_t matrix, uint64_t norm, float fnorm)	/* input of a product: 8-bit norm(X) */
{
	const int16_t *g = (const int16_t *)(m->f + norm);
	static float sq[ROWS], mx[ROWS], k[ROWS];
	nl_pick(matrix, m->n);
	const struct nl_view v = nl_view();
	const int R = v.rows;
	EACH(r) { vst1q_f32(sq + r, vdupq_n_f32(0)); vst1q_f32(mx + r, vdupq_n_f32(0)); }
	for (int c = 0; c < H; c++) {
		const float gc = (float)g[c];
		EACH(r) { float32x4_t x = vld1q_f32(XF[c] + r); vst1q_f32(sq + r, vfmaq_f32(vld1q_f32(sq + r), x, x)); vst1q_f32(mx + r, vmaxq_f32(vld1q_f32(mx + r), vabsq_f32(vmulq_n_f32(x, gc)))); }
	}
	block_steps(m, mx, k, R);
	for (int r = 0; r < R; r++)
		m->aunit[r] *= fnorm / sqrtf(sq[r] / H + m->h->eps);
	for (int c = 0; c < H; c++) {
		int8_t *d = nl_in(&v, c);
		const float gc = (float)g[c];
		for (int r = 0; r < R; r += 16)
			#define A4(i) vmulq_f32(vmulq_n_f32(vld1q_f32(XF[c] + r + i), gc), vld1q_f32(k + r + i))
			bytes(d + r, A4(0), A4(4), A4(8), A4(12));
	}
	nl_go();
}
static inline __attribute__((always_inline)) void out_norm(llm *m, const struct nl_view *v, const int parts, const int16_t *g, float fnorm, float fm)	/* X += norm(result) */
{
	static float sq[ROWS], f[ROWS];
	const int R = v->rows;
	EACH(r) vst1q_f32(sq + r, vdupq_n_f32(0));
	for (int c = 0; c < H; c++) {
		const uint8_t *p = nl_res(v, c);
		if (!(c & 63)) nl_wait(parts - 1, c + 64);
		for (int r = 0; r < R; r += 16) { const float32x4x4_t t = result(v, p, r, parts, v->u[c]); for (int i = 0; i < 4; i++) vst1q_f32(sq + r + 4 * i, vfmaq_f32(vld1q_f32(sq + r + 4 * i), t.val[i], t.val[i])); }
	}
	for (int r = 0; r < R; r++) { const float s = m->aunit[r] * fm; f[r] = s * fnorm / sqrtf(sq[r] / H * s * s + m->h->eps); }
	for (int c = 0; c < H; c++) {
		const uint8_t *p = nl_res(v, c);
		for (int r = 0; r < R; r += 16) { const float32x4x4_t t = result(v, p, r, parts, v->u[c] * (float)g[c]); for (int i = 0; i < 4; i++) vst1q_f32(XF[c] + r + 4 * i, vfmaq_f32(vld1q_f32(XF[c] + r + 4 * i), t.val[i], vld1q_f32(f + r + 4 * i))); }
	}
}
static void block_out(llm *m, uint64_t norm, float fnorm, float fm)
{
	const struct nl_view v = nl_view();
	const int16_t *g = (const int16_t *)(m->f + norm);
	if (v.parts == 4) out_norm(m, &v, 4, g, fnorm, fm); else out_norm(m, &v, 1, g, fnorm, fm);
}
static void block_conv(llm *m, const struct layer_file *l, int c0)
{
	struct mem *b = m->m;
	const int16_t *w = (const int16_t *)(m->f + l->aux);
	static float s[ROWS], mx[ROWS], k[ROWS], G[ROWS + 6 + 16], last[6][H];
	struct nl_view v = nl_view();
	const int R = v.rows, n = m->n;
	static float all[ROWS][H], third[ROWS][H]; static int from[ROWS][7];
	if (!m->chain)
		for (int r = 0; r < n; r++)
			for (int j = 6, a = r; j >= 0; j--) { from[r][j] = 6 + a; a = a >= 0 ? m->parent[a] : a - 1; }
	for (int r = 0; r < R; r++) { s[r] = m->aunit[r] * l->fm1; mx[r] = 0; }
	for (int c = 0; c < H; c++) {
		if (!(c & 63)) nl_wait(0, 2 * H + c + 64);
		const uint8_t *pb = nl_res(&v, c), *pc = nl_res(&v, H + c), *px = nl_res(&v, 2 * H + c);
		float t[7];
		for (int j = 0; j < 7; j++) t[j] = (float)w[j * H + c] * l->ffir;
		for (int j = 0; j < 6; j++) G[j] = (float)b->hist[c0][j][c] * m->hunit[c0][j];
		for (int r = 0; r < R; r += 16) { const float32x4x4_t x = result(&v, pb, r, 1, v.u[c]), y = result(&v, px, r, 1, v.u[2 * H + c]); for (int i = 0; i < 4; i++) { const float32x4_t z = vld1q_f32(s + r + 4 * i); vst1q_f32(G + 6 + r + 4 * i, vmulq_f32(vmulq_f32(x.val[i], z), vmulq_f32(y.val[i], z))); } }
		if (!m->chain) {		/* a tree: collected by columns, summed by rows below */
			for (int r = 0; r < R; r += 16) { const float32x4x4_t y = result(&v, pc, r, 1, v.u[H + c]); for (int i = 0; i < 16 && r + i < n; i++) { all[r + i][c] = G[6 + r + i]; third[r + i][c] = ((const float *)&y)[i] * s[r + i]; } }
			continue;
		}
		for (int r = 0; r < R; r += 16) {
			const float32x4x4_t y = result(&v, pc, r, 1, v.u[H + c]);
			for (int i = 0; i < 4; i++) {
				const float *g = G + r + 4 * i;
				float32x4_t z = vmulq_n_f32(vld1q_f32(g), t[0]);
				for (int j = 1; j < 7; j++) z = vfmaq_n_f32(z, vld1q_f32(g + j), t[j]);
				z = vmulq_f32(z, vmulq_f32(y.val[i], vld1q_f32(s + r + 4 * i)));
				vst1q_f32(mx + r + 4 * i, vmaxq_f32(vld1q_f32(mx + r + 4 * i), vabsq_f32(z)));
				vst1q_f32(YF[c] + r + 4 * i, z);
			}
		}
		for (int j = 0; j < 6; j++) if (n - 6 + j >= 0) last[j][c] = G[n + j];
	}
	if (!m->chain) {
		static float past[6][H];
		for (int j = 0; j < 6; j++) for (int c = 0; c < H; c++) past[j][c] = (float)b->hist[c0][j][c] * m->hunit[c0][j];
		for (int r = 0; r < n; r++) {
			const float *g[7]; float32x4_t big = vdupq_n_f32(1e-30f); static float z[H];
			for (int j = 0; j < 7; j++) g[j] = from[r][j] < 6 ? past[from[r][j]] : all[from[r][j] - 6];
			for (int c = 0; c < H; c += 4) {
				float32x4_t q = vdupq_n_f32(0);
				for (int j = 0; j < 7; j++) q = vfmaq_f32(q, vld1q_f32(g[j] + c), vcvtq_f32_s32(vmovl_s16(vld1_s16(w + j * H + c))));
				q = vmulq_f32(q, vld1q_f32(third[r] + c)); big = vmaxq_f32(big, vabsq_f32(q)); vst1q_f32(z + c, q);
			}
			const float k = 127 / vmaxvq_f32(big); m->aunit[r] = l->ffir / k;
			for (int c = 0; c < H; c += 16) bytes(b->A + r * H + c, vmulq_n_f32(vld1q_f32(z + c), k), vmulq_n_f32(vld1q_f32(z + c + 4), k), vmulq_n_f32(vld1q_f32(z + c + 8), k), vmulq_n_f32(vld1q_f32(z + c + 12), k));
		}
	}
	for (int r = 0; !m->chain && r < n; r++) {
		float big = 1e-30f;
		for (int c = 0; c < H; c++) big = fmaxf(big, fabsf(all[r][c]));
		for (int c = 0; c < H; c++) b->conv[c0][r][c] = (int16_t)lrintf(all[r][c] * 32767 / big);
		m->cunit[c0][r] = big / 32767;
	}
	for (int j = 0; m->chain && j < 6; j++)			/* the last rows stay for the next block */
		if (n - 6 + j >= 0) {
			float big = 1e-30f;
			for (int c = 0; c < H; c++) big = fmaxf(big, fabsf(last[j][c]));
			for (int c = 0; c < H; c++) b->conv[c0][n - 6 + j][c] = (int16_t)lrintf(last[j][c] * 32767 / big);
			m->cunit[c0][n - 6 + j] = big / 32767;
		}
	if (!m->chain) { nl_run(l->m2, b->A, n); return; }
	nl_pick(l->m2, n);
	v = nl_view();
	block_steps(m, mx, k, R);
	for (int c = 0; c < H; c++) {
		int8_t *d = nl_in(&v, c);
		for (int r = 0; r < R; r += 16)
			#define B4(i) vmulq_f32(vld1q_f32(YF[c] + r + i), vld1q_f32(k + r + i))
			bytes(d + r, B4(0), B4(4), B4(8), B4(12));
	}
	nl_go();
}
static void block_ffn(llm *m, const struct layer_file *l)
{
	static float s[ROWS], mx[ROWS], k[ROWS];
	block_in(m, l->w13, l->norm3, l->fnorm3);
	struct nl_view v = nl_view();
	const int R = v.rows;
	for (int r = 0; r < R; r++) { s[r] = m->aunit[r] * l->fw13; mx[r] = 0; }
	for (int c = 0; c < I; c++) {
		const int o = c / 32 * 64 + c % 32;	/* gate and up panels take turns */
		if (!(c & 31)) nl_wait(0, o + 64);
		const uint8_t *pg = nl_res(&v, o), *pu = nl_res(&v, o + 32);
		for (int r = 0; r < R; r += 16) {
			const float32x4x4_t g = result(&v, pg, r, 1, v.u[o]), u = result(&v, pu, r, 1, v.u[o + 32]);
			for (int i = 0; i < 4; i++) {
				const float32x4_t z = vld1q_f32(s + r + 4 * i), a = vmulq_f32(g.val[i], z), y = vmulq_f32(vmulq_f32(a, sigmoid4(a)), vmulq_f32(u.val[i], z));
				vst1q_f32(mx + r + 4 * i, vmaxq_f32(vld1q_f32(mx + r + 4 * i), vabsq_f32(y)));
				vst1_f16(PF[c] + r + 4 * i, vcvt_f16_f32(y));
			}
		}
	}
	nl_pick(l->w2, m->n);
	v = nl_view();
	block_steps(m, mx, k, R);
	for (int c = 0; c < I; c++) {
		int8_t *d = nl_in(&v, c);
		for (int r = 0; r < R; r += 16)
			#define C4(i) vmulq_f32(vcvt_f32_f16(vld1_f16(PF[c] + r + i)), vld1q_f32(k + r + i))
			bytes(d + r, C4(0), C4(4), C4(8), C4(12));
	}
	nl_go();
	block_out(m, l->norm4, l->fnorm4, l->fw2);
}
static void block_forward(llm *m)
{
	struct mem *b = m->m;
	const int R = (m->n + 15) & ~15;
	for (int c = 0; c < H; c++)
		for (int r = 0; r < R; r++)
			XF[c][r] = r < m->n ? (float)b->X[r][c] * (1 / 1048576.0f) : 0;
	for (int l = 0, a = 0, c = 0; l < L; l++) {
		const struct layer_file *f = m->h->layer + l;
		block_in(m, f->m1, f->norm1, f->fnorm1);
		if (f->type == 'c') {
			block_conv(m, f, c++);
		} else {
			for (int i = 0; i < KQVG; i += 32)
				nl_get(i, b->T[0] + i, 3 * H);
			attention_core(m, f, a++);
			nl_run(f->m2, b->A, m->n);
		}
		block_out(m, f->norm2, f->fnorm2, f->fm2);
		block_ffn(m, f);
		for (int i = 0; l == MIND && i < H; i++)
			b->mind[i] = XF[i][m->n - 1];
	}
	for (int r = 0; r < m->n; r++)
		for (int c = 0; c < H; c++)
			b->X[r][c] = (int32_t)lrintf(XF[c][r] * 1048576.0f);
}
