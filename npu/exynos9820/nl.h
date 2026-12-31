/* SPDX-License-Identifier: GPL-3.0-or-later */
/* nl.h: products of byte rows with constant weights on the NPU of the Exynos 9820, up to 256 rows at a time. One caller, no threads, nothing allocated after nl_ready() */
#ifndef NL_H
#define NL_H
#include <stddef.h>
#include <stdint.h>

/* inputs x outputs of the matrices it knows (nl.c: shape[]) */
enum nl_shape { NL_GATE, NL_CONV, NL_QKVG, NL_OUT, NL_DOWN,		/* LFM3-1.7B */
	NL_INTO, NL_BACK, NL_SQUARE, NL_TWICE,				/* Parakeet: into the wide middle, out of it */
	NL_V576, NL_V192, NL_V640, NL_V640B, NL_SHAPES };		/* the voice */

int nl_start(const char *runtime, unsigned long weights);	/* bytes of the pack, 0: one is to be made. Power, Samsung's firmware, then our program on its Cortex-M7: 0 or -1 (says why) */
int nl_load(const char *pack);			/* the packed weights nl_pack() wrote: how many matrices, -1: none, or another version's */
int nl_pack(const char *pack);
int nl_has(uint64_t key);
/* whole numbers w[outputs][inputs], made to fit the streams of this shape; unit: what one step of each output is worth, NULL: 1 */
int nl_add(uint64_t key, int shape, const int8_t *w, const float *unit);
int nl_ready(void);				/* all matrices are there: writes the programs, starts */
int nl_on(void);
void nl_stop(void);
void nl_rest(void);				/* power off until the next product, which then takes some 10 ms longer */
const char *nl_why(void);			/* after -1 */

void nl_run(uint64_t key, const int8_t *a, int rows);	/* a: rows without gaps */
/* the results as 16-bit rows: value * unit * column factor * row factor + bias; or added to y */
void nl_rows16(int16_t *y, int ld, const float *row, const float *column, const float *bias, int add);
void nl_get(int first, int32_t *out, int stride);	/* 32 outputs of all rows, as whole numbers */
/* the same without rows: nl_pick() chooses, the caller writes the input where nl_in() says, nl_go() starts, results come one after the other */
struct nl_view { int8_t *x; const uint8_t *y; const float *u; int K, N, parts, P, rows, po; };	/* rows: a multiple of 16; K: inputs of a part */
void nl_pick(uint64_t key, int rows);
struct nl_view nl_view(void);
void nl_go(void);
void nl_wait(int part, int outputs);		/* before reading result outputs - 1 of a part */
static inline int8_t *nl_in(const struct nl_view *v, int c) { return v->x + (size_t)(c / v->K) * v->K * v->P + ((size_t)(c % 4) * (v->K / 4) + c % v->K / 4) * v->P; }	/* input c: one byte a row */
static inline const uint8_t *nl_res(const struct nl_view *v, int n) { return v->y + ((size_t)(n % 4) * (v->N / 4) + n / 4) * v->po; }	/* result n: 16 low bytes, 16 high bytes, and so on */
double nl_now(void);
#endif
