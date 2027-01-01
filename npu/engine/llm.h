/* SPDX-License-Identifier: GPL-3.0-or-later */
/* llm.h: LFM3 in integers.  One weights file (mapped, read in the order a token needs it), one work buffer, no
 * allocation, one thread.  forward() adds rows after the kept text without changing it; commit() keeps some of them. */
#ifndef LLM_H
#define LLM_H
#include <stdint.h>
#include <stddef.h>

enum { H = 2048, I = 7680, L = 24, NQ = 16, NK = 4, HD = 128, KQVG = 3104, WIN = 256, RING = 320, ROWS = 32, TOPK = 32, NATT = 11, NCONV = 13 };

struct layer_file {		/* 256 bytes; offsets from the start of the file, in reading order */
	uint32_t type, pad;	/* 'c' convolution, 's' sliding window, 'f' global */
	uint64_t norm1, m1, aux, m2, norm2, norm3, w13, w2, norm4;
	/* real value of one unit of ...: a norm's weights; a matrix' output, times the row's input scale; the convolution's
	 * weights; the value scales; the up-projection */
	float fnorm1, fm1, fq, fk, fm2, fnorm2, fnorm3, fw13, fw2, fnorm4, ffir, vunit, uunit, res[31];
};
struct file_head {		/* 8192 bytes */
	char magic[8];		/* "LFM3Q4\0\1" */
	uint64_t bytes, free, sigm, expo, rope, fnorm, head, lo, tok, order;
	uint32_t vocab, panels;	/* tokens that exist; panels of the output matrix (32 tokens each) */
	float ffnorm, fhead, eps, pad;
	struct layer_file layer[L];
};

/* the weights file in memory, in pieces cut at layers (the DSP cannot map 1 GB in one block); one piece on the CPU */
enum { PIECES = 10 };
struct weights { const uint8_t *p[PIECES]; uint32_t from[PIECES]; int n; };	/* piece i holds the file from offset from[i] on; from[0] = 0 */
int llm_cut(const struct file_head *h, uint32_t from[PIECES + 1]);	/* offsets for the DSP; [n] = end of what the model itself needs */
typedef struct llm llm;
size_t llm_size(int ctx);			/* bytes of work buffer for ctx tokens (a multiple of 32) */
llm *llm_init(void *work, const struct weights *w, int ctx);	/* work: 128-byte aligned */
llm *llm_attach(void *work, const struct weights *w, int ctx);	/* the same buffer again, perhaps at another address */
size_t llm_state(const llm *m);			/* bytes of the text read so far */
void llm_save(const llm *m, void *to);		/* 128-byte aligned */
void llm_load(llm *m, const void *from);
int llm_pos(const llm *m);
void llm_rewind(llm *m);			/* forget the text */
/* n <= ROWS tokens after the kept text; parent[r] < r is the row a token follows, -1 the kept text; NULL: a chain.
 * head: 0 none, 1 the best token of the last row, 2 of every row -> llm_best(), 0 when the text is full */
int llm_forward(llm *m, const int32_t *tok, const int8_t *parent, int n, int head, int unit);	/* unit: 0; with two vector units both call it, 0 and 1 */
void llm_units(llm *m, int n);
void llm_taps(llm *m, int32_t *tap, const float c[5]);	/* room for [ROWS][5][H]: what the drafter reads */
void llm_seen(llm *m, const int32_t *rows);	/* the rows of a picture; tokens -1, -2, ... stand for them */
void llm_signs(llm *m, const void *signs);	/* the one-bit first look (signs.c), for single rows */
int llm_best(const llm *m, int row);
extern const uint32_t *volatile llm_not;	/* see llm.c */
extern float llm_lead;
int llm_nth(const llm *m, int row, int n, const uint32_t *may);
int llm_best_unless(const llm *m, int row, int tok, float bar);
void llm_commit(llm *m, const uint8_t *row, int n);	/* keep these rows, in this order; row NULL: the first n */
void llm_logits(llm *m, int row, float *out);	/* tests only: all output values of a row (natural units) */
/* counters for measurements */
extern struct llm_count { uint64_t weight_bytes, macs, cache_bytes; } llm_count;
#endif
