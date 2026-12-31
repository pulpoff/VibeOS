/* SPDX-License-Identifier: GPL-3.0-or-later */
/* voice.h: written by bin/export.py. A voice file starts with this header; every u32 that names data is an offset from the
 * start of the file, 128-byte aligned. Same conventions as the speech-recognition file (stt/eng/fmt.h): fc, norm, dw. */
#pragma once
#include "../hear/ops.h"
typedef struct { u32 w, mul, bias, k, n; float f; u32 wide; } fc;	/* u8 [n/32][k/4][32][4] stored +128, s16 [n] Q15, s32 [n] output units; f = input unit x largest column unit / output unit / 16; wide: two passes */
typedef struct { u32 g, b; float eps; s32 sh; } norm;		/* s16, s32; output = (unit variance Q10 x g) >> sh, + b */
typedef struct { u32 w, b; s32 sh; } dw;			/* s16 [9][C] (first and last row 0), s32 [C] rounding included */
typedef struct { u32 w, b; s32 sh; } triple;			/* s16 [3][C], s32 [C] rounding included; inputs in steps of 1/4096 */
typedef struct {
	norm n1; fc qkv; float fac;	/* q unit x k unit / sqrt(48) x 2^12 / 256 (after the halving in turn()) */
	fc out; norm n2; dw dw; fc ex; s32 shl; fc pr; u32 wide;	/* wide: attention weights in two passes; ex output in Q(11 - shl) */
} block;
typedef struct voice {
	u32 magic, size; s32 lang, vowel, nvoc, nvoice;	/* TTS2; 1: Russian; first vowel's number */
	u32 tok, str, voi, fvoi, phi, ex;	/* s16 [][192] embeddings; tables 256 values + 256 steps: normal distribution over Q11 (Q15), exp(-x) over 0..16 (Q15) */
	float sd, sp[3], sceh, scen;	/* units of the duration, prosody and gain outputs */
	triple pos, proj; norm nen, npr, nac, dn1, dn2; fc dc1, dc2, dout, phead, harm, noise; s32 ds1, ds2;
	block b[11];			/* 0-3 text, 4-5 prosody, 6-10 sound */
} voice;
_Static_assert(sizeof(fc) == 28 && sizeof(block) == 168 && sizeof(voice) == 72 + 24 + 80 + 168 + 8 + 11 * 168, "layout");
