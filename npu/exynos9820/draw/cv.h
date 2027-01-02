/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cv.h: convolutions with constant weights on the NPU of the Exynos 9820: kernels of 1x1 or 3x3, 8-bit input, 16-bit results. One caller, no threads */
#ifndef CV_H
#define CV_H
#include <stddef.h>
#include <stdint.h>
struct cv {			/* W x H: the results' size (the input has a border of one pixel where k is 3) */
	int W, H, C, N, k, sh, rk;	/* C inputs, N results, shift of the sums, low bits of the weights' code */
	int S1;				/* bytes of one weight stream: a quarter of the inputs for one result */
	uint32_t in, out;		/* places in cv_in and cv_out */
	const uint16_t *pin; uint16_t pout[4]; float nz;	/* kernels with holes: which of the 9 places input c has (NULL: all), and every quarter of the results; weights a kernel on average (0: all) */
	/* found by cv_plan */
	int tw, th, cw, ch, ops, ntx, nty; uint32_t tin, tout;	/* a tile: results' size, cells of the input, blocks of ops x 16 results; bytes of one tile's input and results */
	uint32_t w, list; int n; double best;
};
int cv_start(const char *runtime, unsigned long pool, unsigned long in, unsigned long out);
int cv_plan(struct cv *c);		/* the tiles; 0, or -1: does not fit */
int cv_weights(struct cv *c, const int8_t *w, int ld);	/* w[N][ld][k][k], the first C of ld inputs */
uint8_t *cv_stream(const struct cv *c, int n, int b);	/* weights made at run time (rk 7): where result n's stream for the inputs b, b + 4, ... lies: one byte a weight, cv_code(-64..63) */
int cv_live(struct cv *c);		/* instead of cv_weights */
static inline uint8_t cv_code(int v) { const unsigned z = (unsigned)(v << 1 ^ v >> 31); unsigned r = 0; for (int i = 0; i < 7; i++) r = r << 1 | (z >> i & 1); return (uint8_t)r; }
int cv_save(const char *path);		/* all weights as they lie in the chip's memory, and back: then cv_weights() is not needed */
int cv_load(const char *path, struct cv *c, int n);
int cv_done(struct cv *c, int n);	/* all are known: writes the programs, starts */
extern int8_t *cv_in; extern const uint8_t *cv_out;	/* tile by tile: [tile][bank][place][cell], results [tile][bank][place][cell][low 16, high 16] */
void cv_go(struct cv *c);
int cv_ready(struct cv *c);		/* how many tiles' results are there and can be read, while it runs */
void cv_flush(const void *p, size_t n);	/* what was written to cv_in goes to memory: before cv_go() */
double cv_wait(struct cv *c);		/* seconds */
void cv_stop(void);
double cv_now(void);
#endif
