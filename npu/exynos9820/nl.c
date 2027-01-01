/* SPDX-License-Identifier: GPL-3.0-or-later */
/* nl.c: products on the NPU of the Exynos 9820. No containers and no scheduler of Samsung's: the CPU prepares programs for the engine's queue and for its
 * memory controller (a PL330) once, m7.c runs them. README.md describes the registers.
 *
 * A weight is a whole number in a Golomb-Rice code; each output has four streams (one a memory bank) of S1 bytes. The engine has one connection to memory,
 * 8.2 GB/s: everything is arranged so that the weights of the next block come in while this one is worked on. */
#include "nl.h"
#include "npu.h"
#include "sys.h"
#include <arm_neon.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { SETS = 3, TOP = 0x3ff00, MASK = 768, MATS = 800, UNITS = 24 * 25600 + 25 * 17408 + 2 * 11 * 1600 + 4096, XBYTES = 7680 * 256, YBYTES = 15360 * 512 };
static const int setrows[SETS] = { 64, 128, 256 };
/* inputs of a part, outputs, parts, operations of a block in memory, bytes of a weight stream, shift of the results to 16 bits, low bits of the code */
static const struct shape { int K, N, parts, ops, S1, sh, rk; } shape[NL_SHAPES] = {
	{ 2048, 15360, 1, 16, 304, 5, 2 }, { 2048, 6144, 1, 16, 304, 6, 2 }, { 2048, 3104, 1, 16, 304, 4, 2 }, { 2048, 2048, 1, 16, 304, 5, 2 }, { 1920, 2048, 4, 14, 272, 1, 2 },
	{ 1024, 4096, 1, 16, 160, 7, 2 }, { 2048, 1024, 2, 16, 256, 8, 1 }, { 1024, 1024, 1, 16, 128, 7, 1 }, { 1024, 2048, 1, 16, 192, 7, 3 },
	{ 192, 576, 1, 16, 80, 7, 5 }, { 192, 192, 1, 16, 80, 7, 5 }, { 192, 640, 1, 16, 80, 7, 5 }, { 640, 192, 1, 16, 240, 9, 5 },
};
struct mat { uint64_t key; int s; u32 w, unit; u32 list[SETS]; int n[SETS]; };	/* w: offset in the pool */
static struct mat mats[MATS], *cur;
static float units[UNITS]; static u32 nunits;
static struct npu np; static struct npu_net net;
static uint8_t mask[NL_SHAPES][MASK];
static struct { uint32_t bits; int len; } code[6][256];
static int nmats, on, set, P, have, asked, running, got, going;
static u32 xo, yo, hc, seq = 1, first;		/* pool offsets of input, results, control words, and of the first weights */
static volatile u32 *hw; static uint8_t *xc, *yc; static double since, t_go, t_last;	/* our program started; the last product started, ended */
static double best[SETS][NL_SHAPES];
static uint8_t ours[1 << 16]; static size_t ourslen; static int resting;	/* our program's file; the processor has no power */

double nl_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int nl_on(void) { return on; }
const char *nl_why(void) { return np.why; }
static u32 iova(u32 o) { return (u32)np.info.pool_iova + o; }
static void clean(const uint8_t *p, size_t n) { for (size_t i = 0; i < n; i += 64) __asm__ volatile("dc cvac, %0" : : "r"(p + i)); __asm__ volatile("dsb sy"); }
static void forget(const uint8_t *p, size_t n) { for (size_t i = 0; i < n; i += 64) __asm__ volatile("dc civac, %0" : : "r"(p + i)); __asm__ volatile("dsb sy"); }
static int fail(const char *what) { fprintf(stderr, "NPU: %s: %s\n", what, np.why); nl_stop(); return -1; }
static void broken(const char *what) { fprintf(stderr, "NPU: %s\n", what); npu_off(&np); npu_close(&np); exit(9); }	/* systemd starts the service again */

/* ---- programs of the memory controller */
static uint8_t prog[4096]; static int pn;
static void p8(int v) { prog[pn++] = (uint8_t)v; }
static void mov(int r, u32 v) { p8(0xbc); p8(r); p8(v); p8(v >> 8); p8(v >> 16); p8(v >> 24); }
static void copy(u32 from, u32 to, u32 bytes)			/* a multiple of 256, in bursts of 256 */
{
	const u32 n = bytes / 256, q = n / 256, r = n % 256;
	if (bytes % 256 || (from | to) % 16) broken("a copy that is no multiple of 256 bytes");
	mov(0, from); mov(2, to);
	if (q) { p8(0x20); p8(q - 1); p8(0x22); p8(255); p8(0x04); p8(0x08); p8(0x3c); p8(2); p8(0x38); p8(6); }
	if (r) { p8(0x22); p8(r - 1); p8(0x04); p8(0x08); p8(0x3c); p8(2); }
}
static void begin(void) { pn = 0; mov(1, 0x04be52f9); }
static uint8_t *stage; static u32 sbase, sn;			/* programs collect here and go to the pool in one piece */
static u32 put(const void *p, u32 n, u32 align) { sn = (sn + align - 1) / align * align; memcpy(stage + sn, p, n); sn += n; return iova(sbase + sn - n); }
static u32 done(void) { p8(0x13); p8(0); return put(prog, pn, 64); }
/* ---- programs of the engine's queue: 48-bit words */
static uint8_t que[8192]; static int qn;
static void word(u32 hi, u32 lo) { memcpy(que + qn, &lo, 4); que[qn + 4] = (uint8_t)hi; que[qn + 5] = (uint8_t)(hi >> 8); qn += 6; }
static void sreg(u32 a, u32 v) { const u32 op = (a >> 16) == 0x48 ? 8 : (a >> 16) == 0x42 ? 9 : 11; word(op << 12 | (a & 0xffff) >> 2, v); }
static u32 bank(int b, u32 o) { return 0x10000000 + (u32)b * 0x100000 + o; }
struct block { u32 q, qn, dma, dma2; };				/* as m7.c reads it */
static struct { int n; struct { int q, from, to, need; } r[130]; } sched[NL_SHAPES][SETS];	/* results arrive in runs: part, outputs, entries of the list that have to be done */

static void queue(const struct shape *s, int rows, int ops, u32 results, u32 weights, u32 am)	/* one block: `ops` times 16 outputs */
{
	const int w = 16, h = rows / 16, ci = s->K / 4, po = 2 * rows, num = (ci + 15) / 16; const u32 rs = (u32)w / 4;
	qn = 0; sreg(0x480104, 1); sreg(0x420004, 0x81); sreg(0x420040, 0x300); sreg(0x4200a0, rs << 16); sreg(0x420180, (u32)rows >> 4); sreg(0x420240, (u32)ci); sreg(0x420044, 15); sreg(0x420048, 0xffff);
	sreg(0x4201a0, (u32)(w | h << 16)); sreg(0x420788, (u32)(w | h << 16)); sreg(0x42019c, 0); sreg(0x420480, 1 | 1 << 16); sreg(0x420488, 1 | 1 << 8); sreg(0x420784, 1); sreg(0x420580, 0xffff); sreg(0x4205c0, 0xffff);
	sreg(0x420200, (u32)((ci + num - 1) / num | num << 16));	/* 16 inputs a group */
	for (u32 j = 0; j < 16; j++) { sreg(0x420980 + 4 * j, 1); sreg(0x420800 + 8 * j, 0); sreg(0x420804 + 8 * j, 0); sreg(0x420900 + 4 * j, (u32)s->sh | 1u << 28); }	/* bit 28: results of 16 bits */
	for (u32 b = 0; b < 4; b++) { sreg(0x420380 + 4 * b, 2 | (u32)s->rk << 8); sreg(0x420500 + 4 * b, am >> 4); }
	sreg(0x400008, 0x11);
	for (int o = 0; o < ops; o++) {
		for (u32 b = 0; b < 4; b++) sreg(0x420300 + 4 * b, (weights + (u32)(o * 16 * s->S1)) >> 4 | (u32)s->S1 >> 4 << 16);
		for (u32 j = 0; j < 4; j++) sreg(0x4200b0 + 4 * j, (results + ((u32)o * 4 + j) * (u32)po) >> 4 | (j ? 0 : rs << 17));
		sreg(0x400008, 0x11); sreg(0x400004, 0x11); sreg(0x420000, 0x11); word(0x3a00 | 1, 1); sreg(0x400004, 0); sreg(0x400008, 0x11);
	}
	for (u32 j = 1; j < 16; j++) sreg(0x480100 + 4 * j, 0);
	sreg(0x480180, 0x8000); while (qn % 48) que[qn++] = 0;
	if (qn > 0x2000 - 256) broken("a block too long for the queue");
	memset(que + qn, 0, 256);
}
static void plan(struct mat *m, int st)				/* the list of blocks of one matrix for 64, 128 or 256 rows */
{
	const struct shape *s = shape + m->s; const int rows = setrows[st], ci = s->K / 4, po = 2 * rows, ops = s->N / 16;
	const int step = ci * rows + MASK + 2 * s->ops * (4 * po + 16 * s->S1) > TOP ? s->ops / 2 : s->ops;	/* whole blocks where two of them fit beside the input */
	const u32 part = 4 * MASK + (u32)s->N * 4 * (u32)s->S1, am = (u32)(ci * rows), ao = am + MASK, room = (u32)(step * 4 * po), aw = ao + 2 * room, buf = (u32)(step * 16 * s->S1);
	static struct block list[600]; static struct { u32 at, n; } prg[300]; static struct { u32 key, at, n; } seen[NL_SHAPES * SETS * 8]; static int ns;
	struct { int q, o, c; } bl[300]; int nb = 0, n = 0;
	if (aw + 2 * buf > TOP) broken("a shape that does not fit");
	for (int q = 0; q < s->parts; q++) for (int o = 0; o < ops; o += step) { bl[nb].q = q; bl[nb].o = o; bl[nb++].c = ops - o < step ? ops - o : step; }
	/* the queue reads only the M7's memory: the program of a block comes with the block's weights, into the free half of the code cache */
	for (int i = 0; i < nb; i++) {
		const u32 key = (u32)(m->s * SETS + st) << 8 | (u32)(i & 1) << 6 | (u32)bl[i].c; int k = 0;
		while (k < ns && seen[k].key != key) k++;
		if (k == ns) { if (ns == (int)(sizeof seen / sizeof *seen)) broken("too many programs"); queue(s, rows, bl[i].c, ao + (u32)(i & 1) * room, aw + (u32)(i & 1) * buf, am); seen[ns].key = key; seen[ns].at = put(que, (u32)(qn + 255) & ~255u, 256); seen[ns++].n = (u32)qn; }
		prg[i].at = seen[k].at; prg[i].n = seen[k].n;
	}
	#define QAT(i) (0x38000u + (u32)((i) & 1) * 0x2000u)
	#define FETCH(i) { const int o = bl[i].o, g = o / s->ops * s->ops, G = s->N / 16 - g < s->ops ? s->N / 16 - g : s->ops; for (int b = 0; b < 4; b++) copy(iova(m->w) + (u32)bl[i].q * part + 4 * MASK + ((u32)g * 64 + (u32)(b * G + o - g) * 16) * (u32)s->S1, bank(b, aw + (u32)((i) & 1) * buf), (u32)(bl[i].c * 16 * s->S1)); copy(prg[i].at, QAT(i), (prg[i].n + 255) & ~255u); }
	#define INPUT(q) for (int b = 0; b < 4; b++) copy(iova(xo) + (u32)((q) * s->K * rows + b * ci * rows), bank(b, 0), (u32)(ci * rows));
	#define KEEP(i) { const int z = sched[m->s][st].n++; sched[m->s][st].r[z].q = bl[i].q; sched[m->s][st].r[z].from = bl[i].o * 16; sched[m->s][st].r[z].to = (bl[i].o + bl[i].c) * 16; sched[m->s][st].r[z].need = n + 1; \
		for (int b = 0; b < 4; b++) copy(bank(b, ao + (u32)((i) & 1) * room), iova(yo) + (u32)((bl[i].q * s->N + b * s->N / 4 + bl[i].o * 4) * po), (u32)(bl[i].c * 4 * po)); }
	sched[m->s][st].n = 0;
	begin(); INPUT(0) for (int b = 0; b < 4; b++) copy(iova(m->w) + (u32)b * MASK, bank(b, am), MASK);
	FETCH(0) list[n++] = (struct block){ 0, 0, done(), 0 };
	for (int i = 0; i < nb; i++) {				/* block i runs; meanwhile the results of the one before leave and the weights of the next arrive */
		const int turn = i + 1 < nb && bl[i + 1].q != bl[i].q; u32 d = 0;	/* the next one needs another part of the input, which takes this one's place */
		begin(); const int empty = pn;
		if (i && bl[i - 1].q == bl[i].q) KEEP(i - 1)
		if (i + 1 < nb && !turn) FETCH(i + 1)
		if (pn != empty) d = done();
		list[n++] = (struct block){ QAT(i), prg[i].n, d, 0 };
		if (turn) { begin(); KEEP(i) INPUT(bl[i + 1].q) FETCH(i + 1) list[n++] = (struct block){ 0, 0, done(), 0 }; }
	}
	begin(); KEEP(nb - 1) list[n++] = (struct block){ 0, 0, done(), 0 };
	m->n[st] = n; m->list[st] = put(list, (u32)(n * (int)sizeof *list), 64);
}

/* ---- weights */
static void tables(void)
{
	for (int R = 0; R < 6; R++) for (int i = 0; i < 256; i++) { const int v = i - 128, z = v * 2 ^ v >> 31, q = z >> R; uint32_t b = q > 24 ? 0 : (1u << q) - 1; b <<= 1; for (int k = 0; k < R; k++) b = b << 1 | (z >> k & 1); code[R][i].bits = b; code[R][i].len = q > 24 ? 99 : q + 1 + R; }
	for (int i = 0; i < NL_SHAPES; i++) {			/* which places of a 4 x 4 field hold a weight: only the first. 1, then for every input a run of 1 and a run of 15 */
		uint64_t acc = 0; int n = 0, at = 0;
		#define BITS(v, l) { acc = acc << (l) | (v); n += l; while (n >= 8) { n -= 8; mask[i][at++] = (uint8_t)(acc >> n); } }
		BITS(2, 3) for (int k = 0; k < shape[i].K / 4; k++) { BITS(2, 3) BITS(0x3b, 6) }
		if (n) mask[i][at] = (uint8_t)(acc << (8 - n));
	}
}
int nl_has(uint64_t key) { for (int i = 0; i < nmats; i++) if (mats[i].key == key) return 1; return 0; }
static int stream(const struct shape *s, const int8_t *x, uint8_t *out)	/* every fourth number from x on; 0: too long */
{
	uint8_t *d = out, *const e = out + s->S1; uint64_t acc = 0; int n = 0;
	#define EMIT(v, l) { acc = acc << (l) | (v); n += (l); if (n >= 32) { if (d + 4 > e) return 0; n -= 32; const uint32_t z_ = __builtin_bswap32((uint32_t)(acc >> n)); memcpy(d, &z_, 4); d += 4; } }
	for (int i = 0; i < s->K / 4; i++) {
		const int y = x[4 * i], l = code[s->rk][y + 128].len; if (l <= 28) { EMIT(code[s->rk][y + 128].bits, l) continue; }
		const int z = y * 2 ^ y >> 31; int q = z >> s->rk; for (; q >= 16; q -= 16) EMIT(0xffffu, 16)
		uint32_t t = ((1u << q) - 1) << 1; for (int k = 0; k < s->rk; k++) t = t << 1 | (z >> k & 1); EMIT(t, q + 1 + s->rk)
	}
	while (n > 0) { if (d >= e) return 0; *d++ = (uint8_t)(n >= 8 ? acc >> (n - 8) : acc << (8 - n)); n -= 8; }
	memset(d, 0, (size_t)(e - d)); return 1;
}
int nl_add(uint64_t key, int which, const int8_t *w, const float *unit)
{
	const struct shape *s = shape + which; const u32 part = 4 * MASK + (u32)s->N * 4 * (u32)s->S1; const int blk = 16 * s->ops, Kn = s->K * s->parts;
	if (nl_has(key)) return 0;
	const long at = nmats < MATS && nunits + (u32)s->N <= UNITS ? npu_alloc(&np, part * (u32)s->parts) : -1; if (at < 0) return fail("no room for weights");
	struct mat *m = mats + nmats++; *m = (struct mat){ key, which, (u32)at, nunits, { 0 }, { 0 } }; nunits += (u32)s->N;
	for (int b = 0; b < 4 * s->parts; b++) memcpy(np.pool + at + (u32)(b / 4) * part + b % 4 * MASK, mask[which], MASK);
	for (int o = 0; o < s->N; o++, w += Kn) {
		const int g0 = o / blk, len = s->N - g0 * blk < blk ? s->N - g0 * blk : blk; units[m->unit + (u32)o] = (unit ? unit[o] : 1) * (float)(1 << s->sh);
		for (int b = 0; b < 4 * s->parts; b++) {
			uint8_t out[512]; if (!stream(s, w + b / 4 * s->K + b % 4, out)) { fprintf(stderr, "NPU: shape %d, output %d: its weights do not fit\n", which, o); return -1; }
			memcpy(np.pool + at + (u32)(b / 4) * part + 4 * MASK + ((size_t)g0 * (size_t)blk * 4 + (size_t)(b % 4) * (size_t)len + (size_t)(o % blk)) * (size_t)s->S1, out, (size_t)s->S1);
		}
	}
	return 0;
}
/* a pack: this head, the matrices (w, unit: places within this pack), their units, and from the next 4096 on the weights as they lie in the pool */
struct packed { char id[8]; u32 bytes; int nmats; u32 nunits; };
#define PACK_ID "NLPACK02"
int nl_pack(const char *path)					/* written beside its place and moved there whole */
{
	char tmp[300]; snprintf(tmp, sizeof tmp, "%s.new", path); FILE *g = fopen(tmp, "wb"); struct packed h = { { 0 }, np.brk - first, nmats, nunits }; static uint8_t t[1 << 20]; if (!g) return -1;
	memcpy(h.id, PACK_ID, 8); int ok = fwrite(&h, sizeof h, 1, g) == 1;
	for (int i = 0; ok && i < nmats; i++) { struct mat m = mats[i]; m.w -= first; ok = fwrite(&m, sizeof m, 1, g) == 1; }
	ok = ok && fwrite(units, 4, nunits, g) == nunits; fseek(g, (ftell(g) + 4095) / 4096 * 4096, SEEK_SET);
	for (u32 o = first; ok && o < np.brk; o += sizeof t) { const size_t k = np.brk - o < sizeof t ? np.brk - o : sizeof t; memcpy(t, np.pool + o, k); ok = fwrite(t, 1, k, g) == k; }
	if (fclose(g)) ok = 0;
	if (!ok || rename(tmp, path)) { remove(tmp); return -1; }
	return 0;
}
int nl_load(const char *path)					/* behind what is there already: each model has a pack of its own */
{
	FILE *g = fopen(path, "rb"); struct packed h; int ok = g && fread(&h, sizeof h, 1, g) == 1 && !memcmp(h.id, PACK_ID, 8) && h.nmats > 0 && h.nmats <= MATS - nmats && h.nunits <= UNITS - nunits;
	struct mat *const m = mats + nmats; ok = ok && fread(m, sizeof *m, (size_t)h.nmats, g) == (size_t)h.nmats && fread(units + nunits, 4, h.nunits, g) == h.nunits; if (!ok) { if (g) fclose(g); return -1; }
	off_t at = (ftell(g) + 4095) / 4096 * 4096; const long room = npu_alloc(&np, h.bytes); if (room < 0) { fclose(g); return -1; }
	for (int i = 0; i < h.nmats; i++) {			/* a damaged file must not send the memory controller elsewhere */
		const struct shape *s = shape + m[i].s; if (m[i].s < 0 || m[i].s >= NL_SHAPES || m[i].w > h.bytes || (4 * MASK + (u32)s->N * 4 * (u32)s->S1) * (u32)s->parts > h.bytes - m[i].w || m[i].unit > h.nunits || (u32)s->N > h.nunits - m[i].unit) { fclose(g); return -1; }
		m[i].w += (u32)room; m[i].unit += nunits;
	}
	for (u32 o = 0; ok && o < h.bytes;) { const u32 want = h.bytes - o < 1u << 22 ? h.bytes - o : 1u << 22; const ssize_t k = pread(fileno(g), np.pool + room + o, want, at); ok = k > 0; if (ok) o += (u32)k, at += k; }
	fclose(g); if (!ok) return -1;
	nmats += h.nmats; nunits += h.nunits; return h.nmats;
}

/* ---- running */
static int again(void)						/* (re)starts the runtime; the firmware allows a command 3 to 4 seconds */
{
	hw[0] = hw[2] = seq; hw[4] = 0; hw[8] = 0; __asm__ volatile("dsb sy");
	const u32 ofs[1] = { hc }; running = npu_start(&np, &net, ofs); since = t_last = nl_now(); return running < 0;
}
static int halt(void) { if (going) nl_wait(99, 0); hw[0] = ~0u; __asm__ volatile("dsb sy"); return npu_wait(&np, running); }
int nl_start(const char *runtime, unsigned long weights)
{
	tables(); np.spin_us = 100; np.want = weights ? weights + (36ul << 20) : 1520ul << 20;	/* beside the weights: programs, input, results, our program */
	if (npu_open(&np)) { fprintf(stderr, "NPU: %s\n", np.why); return -1; }
	if (npu_power(&np, 933000) || npu_boot(&np)) return fail("start");
	FILE *g = fopen(runtime, "rb"); ourslen = g ? fread(ours, 1, sizeof ours, g) : 0; if (g) fclose(g);
	if (!ourslen) { fprintf(stderr, "NPU: %s is missing\n", runtime); npu_off(&np); npu_close(&np); return -1; }
	if (npu_load(&np, &net, ours, ourslen)) return fail("our program");
	hc = net.io[0].ofs; hw = (volatile u32 *)(np.pool + hc);
	const long x = npu_alloc(&np, XBYTES), y = npu_alloc(&np, YBYTES);
	if (x < 0 || y < 0 || !(xc = sys_map(NPU_MAP_CACHED + (u32)x, XBYTES)) || !(yc = sys_map(NPU_MAP_CACHED + (u32)y, YBYTES))) return fail("buffers");
	xo = (u32)x; yo = (u32)y; first = np.brk; return 0;
}
int nl_ready(void)
{
	stage = calloc(1, 24 << 20); const long at = npu_alloc(&np, 24 << 20); if (!stage || at < 0) return fail("programs");
	sbase = (u32)at; sn = 0; for (int i = 0; i < nmats; i++) for (int st = 0; st < SETS; st++) plan(mats + i, st);
	memcpy(np.pool + sbase, stage, sn); free(stage); __asm__ volatile("dsb sy");
	if (again()) return fail("our program does not start");
	return on = 1, 0;
}
/* nothing to do for a while: the power goes, the weights stay in the pool. A phone that falls asleep now takes nothing away from us */
void nl_rest(void) { if (on && !resting) { halt(); npu_power(&np, 0); resting = 1; } }
static int wake(void)
{
	const u32 brk = np.brk;
	if (npu_power(&np, 933000) || npu_boot(&np) || npu_load(&np, &net, ours, ourslen)) return -1;	/* it was the first in the pool, and is again */
	np.brk = brk; resting = 0; return net.io[0].ofs != hc || again();
}
void nl_stop(void) { if (on && !resting) halt(); on = 0; npu_off(&np); npu_close(&np); }
void nl_pick(uint64_t key, int rows)
{
	if (going) nl_wait(99, 0);
	for (cur = mats; cur->key != key; cur++) if (cur == mats + nmats - 1) broken("an unknown matrix");
	for (set = 0; rows > setrows[set]; set++) ;
	P = setrows[set]; have = (rows + 15) & ~15; asked = rows;
}
struct nl_view nl_view(void) { const struct shape *s = shape + cur->s; return (struct nl_view){ (int8_t *)xc, yc, units + cur->unit, s->K, s->N, s->parts, P, have, 2 * P }; }
void nl_go(void)
{
	const struct shape *s = shape + cur->s; const double t = nl_now(); clean(xc, (size_t)(s->K * s->parts) * (size_t)P); hw[12] = 0;
	/* m7.c ends by itself after about a second without work, before the firmware ends it; a start costs a fraction of a millisecond */
	if (resting ? wake() : (t - since > 1.5 || t - t_last > 0.3) && (halt() || again())) broken(np.why);
	seq = seq + 1 == ~0u ? 1 : seq + 1;
	hw[1] = cur->list[set]; hw[3] = (u32)cur->n[set]; __asm__ volatile("dsb sy"); hw[0] = seq; __asm__ volatile("dsb sy");
	got = 0; going = 1; t_go = nl_now();
}
void nl_wait(int part, int outputs)				/* until these results are there; whatever arrived before is there too */
{
	const struct shape *s = shape + cur->s; const size_t po = 2 * (size_t)P; const int last = sched[cur->s][set].n;
	while (got < last) {
		const int q = sched[cur->s][set].r[got].q, from = sched[cur->s][set].r[got].from, to = sched[cur->s][set].r[got].to, need = sched[cur->s][set].r[got].need;
		if (q > part || (q == part && from >= outputs)) return;
		const double due = t_go + best[set][cur->s] * need / cur->n[set] - 130e-6;	/* the engine is punctual: doze until shortly before (the timer wakes a dozing core every 100 us), then watch */
		while ((int)hw[12] < need && !hw[5]) if (best[set][cur->s] > 0 && nl_now() < due) __asm__ volatile("wfe"); else if (nl_now() - t_go > 2.5) broken("no result");
		if (hw[5]) broken("a program failed");
		for (int b = 0; b < 4; b++) forget(yc + ((size_t)q * (size_t)s->N + (size_t)b * (size_t)(s->N / 4) + (size_t)from / 4) * po, (size_t)(to - from) / 4 * po);
		got++;
	}
	if (going) { while (hw[4] != seq && nl_now() - t_go < 3) {} going = 0; t_last = nl_now(); const double e = t_last - t_go; if (best[set][cur->s] <= 0 || e < best[set][cur->s]) best[set][cur->s] = e; }
}
static inline void turn16(const uint8x16_t *x, uint8x16_t *y)	/* 16 x 16 bytes, rows and columns exchanged */
{
	uint8x16_t a[16], b[16];
	for (int i = 0; i < 8; i++) { a[2 * i] = vzip1q_u8(x[i], x[i + 8]); a[2 * i + 1] = vzip2q_u8(x[i], x[i + 8]); }
	for (int i = 0; i < 8; i++) { b[2 * i] = vzip1q_u8(a[i], a[i + 8]); b[2 * i + 1] = vzip2q_u8(a[i], a[i + 8]); }
	for (int i = 0; i < 8; i++) { a[2 * i] = vzip1q_u8(b[i], b[i + 8]); a[2 * i + 1] = vzip2q_u8(b[i], b[i + 8]); }
	for (int i = 0; i < 8; i++) { y[2 * i] = vzip1q_u8(a[i], a[i + 8]); y[2 * i + 1] = vzip2q_u8(a[i], a[i + 8]); }
}
void nl_run(uint64_t key, const int8_t *a, int rows)
{
	static const uint8_t none[7680]; nl_pick(key, rows); const struct shape *s = shape + cur->s; const int K = s->K * s->parts;
	for (int q = 0; q < s->parts; q++) for (int c = 0; c < s->K; c += 16) for (int r0 = 0; r0 < have; r0 += 16) {
		uint8x16_t x[16], y[16];
		for (int r = 0; r < 16; r++) x[r] = vld1q_u8(r0 + r < rows ? (const uint8_t *)a + (size_t)(r0 + r) * (size_t)K + q * s->K + c : none);
		turn16(x, y);
		for (int j = 0; j < 16; j++) vst1q_u8(xc + (size_t)(q * s->K) * (size_t)P + ((size_t)(j % 4) * (size_t)(s->K / 4) + (size_t)((c + j) / 4)) * (size_t)P + r0, y[j]);
	}
	nl_go();
}
void nl_rows16(int16_t *y, int ld, const float *rf, const float *cf, const float *bias, int add)
{
	const int N = shape[cur->s].N, parts = shape[cur->s].parts; const size_t one = (size_t)N * 2 * (size_t)P; const float *u = units + cur->unit;
	for (int n = 0; n < N; n += 8) {
		if (!(n & 63)) nl_wait(parts - 1, n + 64);
		const float32x4_t c0 = vmulq_f32(vld1q_f32(u + n), vld1q_f32(cf + n)), c1 = vmulq_f32(vld1q_f32(u + n + 4), vld1q_f32(cf + n + 4)), b0 = vld1q_f32(bias + n), b1 = vld1q_f32(bias + n + 4);
		for (int r = 0; r < have; r += 16) {
			int32x4_t e[8][4];
			for (int i = 0; i < 8; i++) {
				const uint8_t *p = yc + ((size_t)((n + i) % 4) * (size_t)(N / 4) + (size_t)((n + i) / 4)) * 2 * (size_t)P + 2 * r;
				for (int q = 0; q < parts; q++, p += one) {
					const uint8x16_t lo = vld1q_u8(p), hi = vld1q_u8(p + 16); const int16x8_t a = vreinterpretq_s16_u8(vzip1q_u8(lo, hi)), b = vreinterpretq_s16_u8(vzip2q_u8(lo, hi));
					if (!q) { e[i][0] = vmovl_s16(vget_low_s16(a)); e[i][1] = vmovl_high_s16(a); e[i][2] = vmovl_s16(vget_low_s16(b)); e[i][3] = vmovl_high_s16(b); }
					else { e[i][0] = vaddw_s16(e[i][0], vget_low_s16(a)); e[i][1] = vaddw_high_s16(e[i][1], a); e[i][2] = vaddw_s16(e[i][2], vget_low_s16(b)); e[i][3] = vaddw_high_s16(e[i][3], b); }
				}
			}
			for (int q = 0; q < 4; q++) {
				float32x4_t x[2][4];
				for (int h = 0; h < 2; h++) { const int32x4_t z0 = e[4 * h][q], z1 = e[4 * h + 1][q], z2 = e[4 * h + 2][q], z3 = e[4 * h + 3][q], k0 = vzip1q_s32(z0, z2), k1 = vzip2q_s32(z0, z2), k2 = vzip1q_s32(z1, z3), k3 = vzip2q_s32(z1, z3); x[h][0] = vcvtq_f32_s32(vzip1q_s32(k0, k2)); x[h][1] = vcvtq_f32_s32(vzip2q_s32(k0, k2)); x[h][2] = vcvtq_f32_s32(vzip1q_s32(k1, k3)); x[h][3] = vcvtq_f32_s32(vzip2q_s32(k1, k3)); }
				for (int i = 0; i < 4; i++) { const int row = r + 4 * q + i; if (row >= asked) break; const float32x4_t f = vdupq_n_f32(rf[row]); const int16x8_t w = vqmovn_high_s32(vqmovn_s32(vcvtnq_s32_f32(vfmaq_f32(b0, vmulq_f32(x[0][i], c0), f))), vcvtnq_s32_f32(vfmaq_f32(b1, vmulq_f32(x[1][i], c1), f))); int16_t *o = y + (size_t)row * (size_t)ld + n; vst1q_s16(o, add ? vqaddq_s16(vld1q_s16(o), w) : w); }
			}
		}
	}
}
void nl_get(int n0, int32_t *out, int stride)			/* 32 outputs of all rows (rounded up to 16) in whole units of 1 */
{
	const int N = shape[cur->s].N, parts = shape[cur->s].parts; const float *u = units + cur->unit + n0; nl_wait(parts - 1, n0 + 32);
	for (int i = 0; i < 32; i++) {
		const uint8_t *p = yc + ((size_t)((n0 + i) % 4) * (size_t)(N / 4) + (size_t)((n0 + i) / 4)) * 2 * (size_t)P;
		for (int r = 0; r < have; r += 16) {
			int32x4_t e[4]; const uint8_t *z = p + 2 * r;
			for (int q = 0; q < parts; q++, z += (size_t)N * 2 * (size_t)P) {
				const uint8x16_t lo = vld1q_u8(z), hi = vld1q_u8(z + 16); const int16x8_t a = vreinterpretq_s16_u8(vzip1q_u8(lo, hi)), b = vreinterpretq_s16_u8(vzip2q_u8(lo, hi));
				if (!q) { e[0] = vmovl_s16(vget_low_s16(a)); e[1] = vmovl_high_s16(a); e[2] = vmovl_s16(vget_low_s16(b)); e[3] = vmovl_high_s16(b); }
				else { e[0] = vaddw_s16(e[0], vget_low_s16(a)); e[1] = vaddw_high_s16(e[1], a); e[2] = vaddw_s16(e[2], vget_low_s16(b)); e[3] = vaddw_high_s16(e[3], b); }
			}
			int32_t t[16]; for (int q = 0; q < 4; q++) vst1q_s32(t + 4 * q, vcvtnq_s32_f32(vmulq_n_f32(vcvtq_f32_s32(e[q]), u[i])));
			for (int q = 0; q < 16; q++) out[(size_t)(r + q) * (size_t)stride + i] = t[q];
		}
	}
}
