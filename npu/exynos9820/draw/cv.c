/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cv.c: see cv.h. The same way of working as nl.c: the CPU writes programs for the engine's queue and the memory controller once, m7.c runs them. While a block of
 * 16 x ops results is computed, the results of the one before leave and the weights of the next arrive */
#include "cv.h"
#include "npu.h"
#include "sys.h"
#include <arm_neon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
enum { TOP = 0x3ff00, MASK = 2048, STAGE = 32 << 20 };
static struct npu np; static struct npu_net net; static uint8_t ours[1 << 16]; static size_t ourslen;
static u32 xo, yo, hc, seq = 1, first; static volatile u32 *hw; static int running; static double since, t_go;
int8_t *cv_in; const uint8_t *cv_out; static size_t insize, outsize;
double cv_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static u32 iova(u32 o) { return (u32)np.info.pool_iova + o; }
static void clean(const void *q, size_t n) { const uint8_t *p = q; for (size_t i = 0; i < n; i += 64) __asm__ volatile("dc cvac, %0" : : "r"(p + i)); __asm__ volatile("dsb sy"); }
static void forget(const void *q, size_t n) { const uint8_t *p = q; for (size_t i = 0; i < n; i += 64) __asm__ volatile("dc civac, %0" : : "r"(p + i)); __asm__ volatile("dsb sy"); }
static void broken(const char *what) { fprintf(stderr, "NPU: %s %s\n", what, np.why); npu_off(&np); npu_close(&np); exit(9); }
/* programs of the memory controller */
static uint8_t prog[4096]; static int pn;
static void p8(int v) { if (pn == sizeof prog) broken("a transfer too long"); prog[pn++] = (uint8_t)v; }
static void mov(int r, u32 v) { p8(0xbc); p8(r); p8(v); p8(v >> 8); p8(v >> 16); p8(v >> 24); }
static void copy(u32 from, u32 to, u32 bytes)
{
	const u32 n = bytes / 256, q = n / 256, r = n % 256; if (bytes % 256 || (from | to) % 16) broken("a copy that is no multiple of 256 bytes");
	mov(0, from); mov(2, to);
	if (q) { p8(0x20); p8(q - 1); p8(0x22); p8(255); p8(0x04); p8(0x08); p8(0x3c); p8(2); p8(0x38); p8(6); }
	if (r) { p8(0x22); p8(r - 1); p8(0x04); p8(0x08); p8(0x3c); p8(2); }
}
static void begin(void) { pn = 0; mov(1, 0x04be52f9); }
static uint8_t *stage; static u32 sbase, sn;
static u32 put(const void *p, u32 n, u32 align) { sn = (sn + align - 1) / align * align; if (sn + n > STAGE) broken("too many programs"); memcpy(stage + sn, p, n); sn += n; return iova(sbase + sn - n); }
static u32 done(void) { p8(0x13); p8(0); return put(prog, pn, 64); }
/* programs of the engine's queue */
static uint8_t que[16384]; static int qn;
static void word(u32 hi, u32 lo) { memcpy(que + qn, &lo, 4); que[qn + 4] = (uint8_t)hi; que[qn + 5] = (uint8_t)(hi >> 8); qn += 6; }
static void sreg(u32 a, u32 v) { const u32 op = (a >> 16) == 0x48 ? 8 : (a >> 16) == 0x42 ? 9 : 11; word(op << 12 | (a & 0xffff) >> 2, v); }
static u32 bank(int b, u32 o) { return 0x10000000 + (u32)b * 0x100000 + o; }
static int up(int n, int a) { return (n + a - 1) / a * a; }
struct block { u32 q, qn, dma, dma2; };
static inline int used(const struct cv *c, int ph, int q) { return c->k == 1 ? 1 : (c->pin ? c->pin[q] : 511) & (c->pout[0] ? c->pout[ph] : 511); }
static u32 maskof(const struct cv *c, int ph, int b, uint8_t *out)	/* which places of each 4 x 4 field of bank b hold a weight: runs of places with and without one; zeros where a weight belongs are sent as values */
{
	uint64_t acc = 0; int n = 0, kind = -1, run = 0; u32 at = 0;
	#define RICE2(v) { const int v_ = (v), q_ = v_ >> 2; for (int i_ = 0; i_ < q_; i_ += 16) { const int m_ = q_ - i_ < 16 ? q_ - i_ : 16; acc = acc << m_ | ((1u << m_) - 1); n += m_; while (n >= 8) { n -= 8; out[at++] = (uint8_t)(acc >> n); } } acc = acc << 3 | (v_ & 1) << 1 | (v_ >> 1 & 1); n += 3; while (n >= 8) { n -= 8; out[at++] = (uint8_t)(acc >> n); } }
	for (int q = b; q < c->C; q += 4) { const int u = used(c, ph, q); for (int p = 0; p < 16; p++) { const int k = c->k == 1 ? p == 0 : p % 4 < 3 && p < 12 && u >> (p / 4 * 3 + p % 4) & 1; if (kind < 0) { kind = k; RICE2(k ? 1 : 2) } if (k != kind) { RICE2(run) run = 0; kind = k; } run++; } }
	RICE2(run) if (n) out[at++] = (uint8_t)(acc << (8 - n));
	while (at % 16) out[at++] = 0;
	return at;
}
static void queue(const struct cv *c, int tw, int th, int ops, int ph, u32 results, u32 weights, u32 am)	/* ph: the quarter of the results, where each has a mask of its own */
{
	const int iw = tw + c->k - 1, ih = th + c->k - 1, rs = up(iw, 4) / 4, ro = up(tw, 4) / 4, deep = c->C / 4, kc = 1, most = 32 / kc, num = up(deep, most) / most; const u32 ics = (u32)(rs * (up(ih, 4) / 4)), ocs = (u32)(2 * ro * (up(th, 4) / 4));
	#define TILE(n) up(n < 16 ? n : 16, 4)
	qn = 0; sreg(0x480104, 1); sreg(0x420004, 0x81); sreg(0x420040, 0x300); sreg(0x4200a0, (u32)rs << 16); sreg(0x420180, ics); sreg(0x420240, (u32)deep); sreg(0x420044, 15); sreg(0x420048, 0xffff);
	sreg(0x4201a0, (u32)(TILE(tw) | TILE(th) << 16)); sreg(0x420788, (u32)(tw | th << 16)); sreg(0x42019c, 0); sreg(0x420480, (u32)(c->k | c->k << 16)); sreg(0x420488, (u32)((c->k + 6) >> 2 | ((c->k + 6) >> 2) << 8)); sreg(0x420784, 1); sreg(0x420580, 0xffff); sreg(0x4205c0, 0xffff);
	sreg(0x420200, (u32)(up(deep, num) / num | num << 16));
	for (u32 j = 0; j < 16; j++) { sreg(0x420980 + 4 * j, 1); sreg(0x420800 + 8 * j, 0); sreg(0x420804 + 8 * j, 0); sreg(0x420900 + 4 * j, (u32)c->sh | 1u << 28); }
	for (u32 b = 0; b < 4; b++) { sreg(0x420380 + 4 * b, 2 | (u32)c->rk << 8); sreg(0x420500 + 4 * b, (am + (u32)ph * MASK) >> 4); }
	sreg(0x400008, 0x11);
	for (int o = 0; o < ops; o++) {
		for (u32 b = 0; b < 4; b++) sreg(0x420300 + 4 * b, (weights + (u32)(o * 16 * c->S1)) >> 4 | (u32)c->S1 >> 4 << 16);
		for (u32 j = 0; j < 4; j++) sreg(0x4200b0 + 4 * j, (results >> 4) + ((u32)o * 4 + j) * ocs | (j ? 0 : (u32)ro << 17));
		sreg(0x400008, 0x11); sreg(0x400004, 0x11); sreg(0x420000, 0x11); word(0x3a00 | 1, 1); sreg(0x400004, 0); sreg(0x400008, 0x11);
	}
	for (u32 j = 1; j < 16; j++) sreg(0x480100 + 4 * j, 0);
	sreg(0x480180, 0x8000); while (qn % 48) que[qn++] = 0;
	if (qn > 0x2000 - 256) broken("a block too long for the queue");
	memset(que + qn, 0, 256);
}
#include "plan.h"
int cv_weights(struct cv *c, const int8_t *w, int ld)
{
	const int kk = c->k * c->k, blk = 16 * c->ops; const u32 per = (u32)up(blk / 16 * 16 * c->S1, 256); int worst = 0;
	const long at = npu_alloc(&np, 4 * (4 * MASK + per * (u32)(c->N / blk))); if (at < 0) return -1; c->w = (u32)at; static uint8_t m[65536]; for (int ph = 0; ph < 4; ph++) for (int b = 0; b < 4; b++) { memset(m, 0, MASK); if (maskof(c, ph, b, m) > MASK) { fprintf(stderr, "a mask too long\n"); return -1; } memcpy(np.pool + at + (ph * 4 + b) * MASK, m, MASK); }
	for (int n = 0; n < c->N; n++) for (int b = 0; b < 4; b++) {
		uint8_t o[16384]; uint64_t acc = 0; int nb = 0, d = 0; const int8_t *x = w + (size_t)n * (size_t)(ld * kk);
		for (int i = b; i < c->C; i += 4) for (int j = 0; j < kk; j++) {
			if (!(used(c, n * 4 / c->N, i) >> j & 1)) continue;
			const int y = x[i * kk + j], z = y * 2 ^ y >> 31; int q = z >> c->rk; while (q >= 16) { acc = acc << 16 | 0xffff; nb += 16; q -= 16; while (nb >= 8) { nb -= 8; o[d++] = (uint8_t)(acc >> nb); } }
			uint32_t t = ((1u << q) - 1) << 1; for (int k = 0; k < c->rk; k++) t = t << 1 | (z >> k & 1);
			acc = acc << (q + 1 + c->rk) | t; nb += q + 1 + c->rk; while (nb >= 8) { nb -= 8; o[d++] = (uint8_t)(acc >> nb); } if (d > c->S1 + 8) break;
		}
		if (nb) o[d++] = (uint8_t)(acc << (8 - nb)); if (d > worst) worst = d; if (d > c->S1) { fprintf(stderr, "a weight stream of %d bytes, %d are planned\n", d, c->S1); return -1; }
		memset(o + d, 0, (size_t)(c->S1 - d)); memcpy(np.pool + at + 16 * MASK + (size_t)(n / blk) * 4 * per + (size_t)b * per + (size_t)(n % blk) * (size_t)c->S1, o, (size_t)c->S1);
	}
	return worst;
}
uint8_t *cv_stream(const struct cv *c, int n, int b) { const int blk = 16 * c->ops; const u32 per = (u32)up(blk * c->S1, 256); return np.pool + c->w + 16 * MASK + (size_t)(n / blk) * 4 * per + (size_t)b * per + (size_t)(n % blk) * (size_t)c->S1; }
static u32 weigh(const struct cv *c) { const int blk = 16 * c->ops; return 4 * (16 * MASK + (u32)up(blk * c->S1, 256) * (u32)(c->N / blk)); }
static void masks_to(const struct cv *c) { static uint8_t m[65536]; for (int ph = 0; ph < 4; ph++) for (int b = 0; b < 4; b++) { memset(m, 0, MASK); if (maskof(c, ph, b, m) > MASK) broken("a mask too long"); memcpy(np.pool + c->w + (ph * 4 + b) * MASK, m, MASK); } }
int cv_live(struct cv *c) { const long at = npu_alloc(&np, weigh(c)); if (at < 0) return -1; c->w = (u32)at; masks_to(c); memset(np.pool + at + 64 * MASK / 4, 0, weigh(c) - 16 * MASK); return 0; }
static void plan(struct cv *c)
{
	static struct block list[4096]; const int tiles = c->ntx * c->nty, blocks = c->N / 16 / c->ops, masks = c->pout[0] ? 4 : 1; const u32 i1 = c->tin / 4, am = i1, ao = am + (u32)masks * MASK, room = (u32)(c->ops * 8 * c->tw * c->th), per = (u32)up(c->ops * 16 * c->S1, 256), aw = ao + 2 * room; u32 qat[2][4], ql[2][4]; int n = 0;
	if (masks > 1 && blocks % 4) broken("a quarter of the results is no whole number of blocks");
	for (int h = 0; h < 2; h++) for (int m = 0; m < masks; m++) { queue(c, c->tw, c->th, c->ops, m, ao + (u32)h * room, aw + (u32)h * per, am); qat[h][m] = put(que, (u32)(qn + 255) & ~255u, 256); ql[h][m] = (u32)qn; }
	#define PH(i) (masks > 1 ? (i) * 4 / blocks : 0)
	#define QAT(i) (0x38000u + (u32)((i) & 1) * 0x2000u)
	#define FETCH(i) { for (int b = 0; b < 4; b++) copy(iova(c->w) + 16 * MASK + (u32)(i) * 4 * per + (u32)b * per, bank(b, aw + (u32)((i) & 1) * per), per); copy(qat[(i) & 1][PH(i)], QAT(i), (ql[(i) & 1][PH(i)] + 255) & ~255u); }
	#define KEEP(t, i) for (int b = 0; b < 4; b++) copy(bank(b, ao + (u32)((i) & 1) * room), iova(yo) + c->out + (u32)(t) * c->tout + (u32)b * (c->tout / 4) + (u32)(i) * room, room);
	begin(); for (int m = 0; m < masks; m++) for (int b = 0; b < 4; b++) copy(iova(c->w) + (u32)(m * 4 + b) * MASK, bank(b, am + (u32)m * MASK), MASK); list[n++] = (struct block){ 0, 0, done(), 0 };
	for (int t = 0; t < tiles; t++) {
		begin(); if (t) KEEP(t - 1, blocks - 1) for (int b = 0; b < 4; b++) copy(iova(xo) + c->in + (u32)t * c->tin + (u32)b * i1, bank(b, 0), i1); FETCH(0) list[n++] = (struct block){ 0, 0, done(), 0 };
		for (int i = 0; i < blocks; i++) { begin(); const int none = pn; if (i) KEEP(t, i - 1) if (i + 1 < blocks) FETCH(i + 1) list[n++] = (struct block){ QAT(i), ql[i & 1][PH(i)], pn != none ? done() : 0, 0 }; if (n > 4090) broken("too many blocks"); }
	}
	begin(); KEEP(tiles - 1, blocks - 1) list[n++] = (struct block){ 0, 0, done(), 0 };
	c->n = n; c->list = put(list, (u32)(n * (int)sizeof *list), 64);
}
static int again(void) { hw[0] = hw[2] = seq; hw[4] = 0; hw[8] = 0; __asm__ volatile("dsb sy"); const u32 ofs[1] = { hc }; running = npu_start(&np, &net, ofs); since = cv_now(); return running < 0; }
static int halt(void) { hw[0] = ~0u; __asm__ volatile("dsb sy"); return npu_wait(&np, running); }
int cv_start(const char *runtime, unsigned long pool, unsigned long in, unsigned long out)
{
	np.spin_us = 100; np.want = pool + in + out + STAGE + (4ul << 20); if (npu_open(&np)) { fprintf(stderr, "NPU: %s\n", np.why); return -1; }
	if (npu_power(&np, 933000) || npu_boot(&np)) broken("start");
	FILE *g = fopen(runtime, "rb"); ourslen = g ? fread(ours, 1, sizeof ours, g) : 0; if (g) fclose(g); if (!ourslen || npu_load(&np, &net, ours, ourslen)) broken("our program");
	hc = net.io[0].ofs; hw = (volatile u32 *)(np.pool + hc); const long x = npu_alloc(&np, in), y = npu_alloc(&np, out); insize = in; outsize = out;
	if (x < 0 || y < 0 || !(cv_in = sys_map(NPU_MAP_CACHED + (u32)x, in)) || !(cv_out = sys_map(NPU_MAP_CACHED + (u32)y, out))) broken("buffers");
	xo = (u32)x; yo = (u32)y; first = np.brk; return 0;
}
struct kept { char id[8]; u32 bytes, n; };
#define KEPT_ID "CVPACK01"
int cv_save(const char *path)
{
	char tmp[300]; snprintf(tmp, sizeof tmp, "%s.new", path); FILE *g = fopen(tmp, "wb"); struct kept h = { { 0 }, np.brk - first, 0 }; static uint8_t t[1 << 20]; if (!g) return -1;
	memcpy(h.id, KEPT_ID, 8); int ok = fwrite(&h, sizeof h, 1, g) == 1; fseek(g, 4096, SEEK_SET); for (u32 o = first; ok && o < np.brk; o += sizeof t) { const size_t k = np.brk - o < sizeof t ? np.brk - o : sizeof t; memcpy(t, np.pool + o, k); ok = fwrite(t, 1, k, g) == k; }
	if (fclose(g)) ok = 0; if (!ok || rename(tmp, path)) { remove(tmp); return -1; } return 0;
}
int cv_load(const char *path, struct cv *c, int n)
{
	struct kept h; u32 all = 0; for (int i = 0; i < n; i++) { if (c[i].rk == 7) continue; c[i].w = first + all; all += (weigh(c + i) + 4095) & ~4095u; }
	FILE *g = fopen(path, "rb"); int ok = g && fread(&h, sizeof h, 1, g) == 1 && !memcmp(h.id, KEPT_ID, 8) && h.bytes == all && npu_alloc(&np, all) == (long)first;
	for (u32 o = 0; ok && o < all;) { const u32 want = all - o < 1u << 22 ? all - o : 1u << 22; const ssize_t k = pread(fileno(g), np.pool + first + o, want, 4096 + (off_t)o); ok = k > 0; if (ok) o += (u32)k; }
	if (g) fclose(g); return ok ? 0 : -1;
}
int cv_done(struct cv *c, int n)
{
	stage = calloc(1, STAGE); const long at = npu_alloc(&np, STAGE); if (!stage || at < 0) broken("programs"); sbase = (u32)at; sn = 0;
	for (int i = 0; i < n; i++) plan(c + i);
	memcpy(np.pool + sbase, stage, sn); free(stage); fprintf(stderr, "programs: %u KB, pool used: %u MB\n", sn >> 10, np.brk >> 20); __asm__ volatile("dsb sy"); if (again()) broken("our program does not start");
	return 0;
}
void cv_flush(const void *p, size_t n) { const uint8_t *q = (const uint8_t *)((uintptr_t)p & ~(uintptr_t)63), *e = (const uint8_t *)p + n; for (; q < e; q += 64) __asm__ volatile("dc cvac, %0" : : "r"(q)); }
static int seen;
int cv_ready(struct cv *c)			/* a tile's last results leave with the first step of the next one */
{
	const int blocks = c->N / 16 / c->ops, all = c->ntx * c->nty; if (hw[5]) return 0;
	int n = ((int)hw[12] - 2) / (blocks + 1); n = n < 0 ? 0 : n > all ? all : n; __asm__ volatile("dmb ish"); if (n > seen) forget(cv_out + c->out + (size_t)seen * c->tout, (size_t)(n - seen) * c->tout), seen = n; return n;
}
void cv_go(struct cv *c)
{
	seen = 0; if (cv_now() - since > 1.0 && (halt() || again())) broken("restart");
	seq = seq + 1 == ~0u ? 1 : seq + 1; hw[12] = 0; hw[1] = c->list; hw[3] = (u32)c->n; __asm__ volatile("dsb sy"); hw[0] = seq; __asm__ volatile("dsb sy"); t_go = cv_now();
}
double cv_wait(struct cv *c)
{
	while (hw[4] != seq) { if (hw[5]) { fprintf(stderr, "fault %08x at block %u: %08x %08x %08x %08x\n", hw[5], hw[12], hw[6], hw[7], hw[9], hw[10]); broken("a program failed"); } if (cv_now() - t_go > 2.5) { fprintf(stderr, "done %u of %d\n", hw[12], c->n); broken("no result"); } }
	const double t = cv_now() - t_go; forget(cv_out + c->out + (size_t)seen * c->tout, (size_t)c->tout * (size_t)(c->ntx * c->nty - seen)); seen = c->ntx * c->nty; return t;
}
void cv_stop(void) { halt(); npu_off(&np); npu_close(&np); }
