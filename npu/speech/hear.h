/* SPDX-License-Identifier: GPL-3.0-or-later */
/* hear.h: FastConformer speech recognition in integers. One thread, no locks, no allocation:
 * stt_plan says how much work memory a model needs, stt_open places everything in it once, stt_run only reuses it. */
#pragma once
#include "hearfile.h"
enum { OP_MEL, OP_SUB, OP_MATMUL, OP_REQUANT, OP_QUANT, OP_NORM, OP_SWISH, OP_ATT_MATMUL, OP_ATT_REQUANT, OP_ATT_PACK, OP_SOFTMAX, OP_DWCONV, OP_GLU, OP_ADD, OP_HEAD, OP_DECODE, OP_N };
#define OP_NAMES { "log-mel", "subsampling", "matmul", "requant", "quant", "layernorm", "swish", "attention matmul", "attention requant", "attention pack", "softmax", "dwconv", "glu", "add", "ctc head", "transducer" }
typedef unsigned long long u64;
typedef struct { float f; s32 sum; int R, e; } rowin;	/* how a row was made into bytes: unit, sum, factor, shift */
typedef struct {
	const hdr *h; const u8 *b;		/* the mapped file */
	int F1, F2, F3, block;			/* block: rows taken through a feed-forward pair at a time */
	s16 *lm, *mel, *r0, *r1, *px, *flat, *zero, *x, *y, *z, *q, *k, *v, *av, *mulk, *rk, *mxk, *two;
	s32 (*re)[32], (*im)[32], (*pw)[32], *acc, *score, *bzero;
	s8 *pk, *a, *au, *av8, *ak, *p, *p2; u8 *kp, *vp; rowq *rq, *rv; rowin *ri, *rw, *rw2;
	s16 *only, *cell, *hs, *in, *gate, *je, *jp, *js, *jo; int *ids;
	float sure;		/* of the last text: the mean logarithm of its probability, a frame */
	u64 mac[OP_N], t[OP_N]; u32 clamped;	/* rows whose factor did not fit: has to stay 0 */
} stt;
u32 stt_plan(stt *s, const void *file, void *work);	/* work = 0: only returns the size; both 128-byte aligned */
int stt_run(stt *s, const s16 *pcm, int n, int ctc, char *text, int cap);	/* 16 kHz, up to tmax * 1280 samples; returns the text's length */
void stt_only(stt *s, const char *language);		/* "ru": from now on only what that language is written with; any other name: everything */
int stt_encode(stt *s, const s16 *pcm, int n);		/* frames; the encoder output is in s->x, D numbers a frame */
u64 stt_clock(void);					/* given by the program around it */
#ifdef STT_TAP
void stt_tap(const char *name, int layer, const s16 *x, int m, int ld, int n);
#define TAP(name, l, x, m, ld, n) stt_tap(name, l, x, m, ld, n)
#else
#define TAP(...)
#endif
