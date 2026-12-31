/* SPDX-License-Identifier: GPL-3.0-or-later */
/* draft.h: DFlash2, the small model that guesses up to 15 words from the big one's inner states */
#ifndef DRAFT_H
#define DRAFT_H
#include "llm.h"
enum { DL = 5, DI = 6144, DB = 16, DPARTS = 4 + DL * 12 + 4 };
struct draft_head { char magic[8]; uint32_t parts, end; uint32_t at[DPARTS]; float f[DPARTS]; };
typedef struct draft draft;
size_t draft_size(int slots);				/* slots: a multiple of 32 */
draft *draft_init(void *work, const void *file, const void *file2, int slots, int vocab, int mask);	/* file2: the part from the fourth layer on, if it lies apart; vocab: guesses come from the first so many columns */
void draft_restart(draft *d, int pos);			/* forget all; the next context row has this position */
void draft_context(draft *d, llm *m, const uint8_t *row, int n, int unit);	/* rows of the big model's last pass, kept ones, in order */
/* guesses behind the token `anchor`: up to `nodes` of them as a tree, tok[0] = anchor, parent[r] < r.  block: rows computed, 2..16 */
int draft_tree(draft *d, llm *m, int anchor, int block, int nodes, int32_t *tok, int8_t *parent, int unit);
#endif
