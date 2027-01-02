/* SPDX-License-Identifier: GPL-3.0-or-later */
/* llm.h: LFM3 in integers.  One weights file (mapped, read in the order a token needs it), one work buffer, no
 * allocation, one thread.  forward() adds rows after the kept text without changing it; commit() keeps some of them. */
#ifndef LLM_H
#define LLM_H
#include <stdint.h>
#include <stddef.h>

enum { H = 2048, I = 7680, L = 24, NQ = 16, NK = 4, HD = 128, KQVG = 3104, WIN = 256, RING = 512, ROWS = 256, TOPK = 32, NATT = 11, NCONV = 13 };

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

typedef struct llm llm;
size_t llm_size(int ctx);			/* bytes of work buffer for ctx tokens (a multiple of 32) */
llm *llm_init(void *work, const void *file, int ctx);	/* work: 128-byte aligned */
int llm_pos(const llm *m);
void llm_rewind(llm *m);			/* forget the text */
/* n <= ROWS tokens after the kept text; parent[r] < r is the row a token follows, -1 the kept text; NULL: a chain.
 * head: 0 none, 1 the best token of the last row, 2 of every row -> llm_best(), 0 when the text is full */
int llm_forward(llm *m, const int32_t *tok, const int16_t *parent, int n, int head);
int llm_best(const llm *m, int row);
void llm_commit(llm *m, const uint8_t *row, int n);	/* keep these rows, in this order; row NULL: the first n */
void llm_logits(llm *m, int row, float *out);	/* tests only: all output values of a row (natural units) */
/* the text read so far as one piece of memory: to come back to it later, also from a file */
size_t llm_state_size(const llm *m);
void llm_state_save(const llm *m, uint8_t *to);
void llm_state_load(llm *m, const uint8_t *from);
enum { MIND = 18, MIND_SIZE = 2048 };
float llm_mind(const llm *m, const float *line);	/* above 0: the side the line was learnt for. line: MIND_SIZE numbers and the line's place */
float llm_lead(const llm *m, int row, int word);	/* how far a word led before the best other one, in natural units */
extern uint8_t *llm_ban; extern int llm_banning;	/* bits of every word; words with one of the bits in llm_banning are not chosen (one row at a time) */

/* two processes write one word: each keeps and reads its own part of every matrix. Shares in thousandths, rising from 0; member 0 is the caller.
 * The others are born before any weight is loaded (a fork breaks large pages, and reading them gets half as fast) */
size_t llm_team_size(void);
void llm_team(void *shared, int members, const int *share);
int llm_parts(const struct file_head *h, const void *shared, int member, uint64_t (*at)[2]);	/* what a member reads of the file: place, length */
void llm_whole(void *shared);			/* a team of one: everything */
void llm_member(const llm *m, const uint8_t *file, void *shared, int me);	/* never returns */

/* counters for measurements */
extern struct llm_count { uint64_t weight_bytes, macs, cache_bytes; } llm_count;
#endif
