/* SPDX-License-Identifier: GPL-3.0-or-later */
/* tok.h: text <-> token numbers.  Engine numbers are output columns (frequent tokens first), not the published ids. */
#ifndef TOK_H
#define TOK_H
#include <stdint.h>
/* text -> tokens; special != 0: "<|im_end|>" and the like become their one token.  Returns the count (at most max). */
int tok_encode(const void *tok, const char *text, int len, int special, int32_t *out, int max);
const char *tok_text(const void *tok, const int32_t *order, int column, int *len);	/* bytes of a token */
int tok_special(const void *tok, const char *name);	/* column of a special token, -1 unknown */
#endif
