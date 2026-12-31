/* SPDX-License-Identifier: GPL-3.0-or-later */
/* hearfile.h: written by ../convert/hear.c. The weight file starts with struct hdr; every u32 that names data is a byte offset from the
 * start of the file, 128-byte aligned. Little endian. The file is mapped and used in place. */
#pragma once
#include "ops.h"
typedef struct {
	u32 w;	/* packed weights u8 [n/32][k/4][32][4], stored + 128 */
	u32 mul;	/* s16 [n] column factor, Q15 */
	u32 bias;	/* s32 [n] in output units */
	u32 k;	/* inputs, multiple of 4 */
	u32 n;	/* outputs, rounded up to 32 */
	float f;	/* input unit x largest column scale / output unit */
	u32 wide;	/* 1: a second pass takes what the rounding to 8 bit left over */
} fc;
_Static_assert(sizeof(fc) == 28, "fc");
typedef struct {
	u32 g;	/* s16 [D] */
	u32 b;	/* s32 [D] */
	float eps;	/* 1e-5 in squared input units */
	s32 sh;	/* output = (unit variance Q10 x g) >> sh, + b */
} norm;
_Static_assert(sizeof(norm) == 16, "norm");
typedef struct {
	u32 w;	/* s16 [9][C] */
	u32 b;	/* s32 [C], rounding included */
	s32 sh;
} dw;
_Static_assert(sizeof(dw) == 12, "dw");
typedef struct {
	norm n1;
	fc f1a;	/* D -> 4D */
	fc f1b;	/* 4D -> D, half step included */
	norm n2;
	fc q;
	fc k;
	fc v;
	fc o;
	u32 bu;	/* s16 [D] pos_bias_u in q units */
	u32 bv;	/* s16 [D] pos_bias_v */
	u32 pos;	/* u8 [H][P/32][K/4][32][4], column c is position tmax-1-c */
	u32 pmul;	/* s16 [H][P] column factors */
	float fac;	/* q unit x k unit / sqrt(K) x 2^12 / 256 */
	float fbd;	/* q unit x largest position scale / sqrt(K) x 2^12 / 256 */
	float fav;	/* v unit / output unit */
	norm n3;
	fc c1;	/* D -> 2D */
	dw dw;	/* batch norm folded in */
	fc c2;
	norm n4;
	fc f2a;
	fc f2b;
	norm n5;	/* its output unit is the next layer's residual unit */
	s32 sh1;	/* 11 - Q of f1a output */
	u32 wq;	/* 1: the attention queries take two passes */
	u32 wp;	/* 1: the probabilities take two passes */
	s32 shc;	/* 11 - Q of the batch norm */
	s32 sh2;	/* 11 - Q of f2a output */
} layer;
_Static_assert(sizeof(layer) == 420, "layer");
typedef struct {
	u32 magic;	/* STT2 */
	u32 size;	/* bytes in the file */
	u32 D;	/* width */
	u32 H;	/* heads */
	u32 L;	/* layers */
	u32 nmel;
	u32 C;	/* subsampling channels */
	u32 vocab;	/* pieces; the blank is number vocab */
	u32 tmax;	/* longest input in 80 ms frames */
	u32 P;	/* 2 tmax rounded up to 32 */
	u32 ntens;	/* entries in the tensor table */
	u32 tens;	/* tensor table: name[48], offset, bytes, type, 0 (for people and tests only) */
	u32 win;	/* s32 [400] Q31 */
	u32 tw;	/* s32 [256][2] cos, -sin, Q31 */
	u32 rev;	/* u8 [256] bit reversal */
	u32 band;	/* u16 [nmel][2] first bin, count */
	u32 melw;	/* s32, Q35 */
	u32 lg;	/* s16 [512] log2 table Q10 */
	u32 sig;	/* s16 [512] sigmoid over Q11, Q15 */
	u32 ex;	/* s16 [512] exp(-x) over 0..16, Q15 */
	u32 pieces;	/* u32 [vocab+1] offsets into the text */
	u32 text;	/* UTF-8 */
	dw s0;	/* conv0: 1 -> C */
	dw s2;
	fc s3;
	dw s5;
	fc s6;
	fc so;	/* C*F -> D; inputs ordered f*C + c */
	fc head;	/* CTC, vocab + 1 outputs; k = 0: none */
	u32 hid;	/* transducer: LSTM width, 0: none */
	u32 nlstm;	/* LSTM layers */
	u32 ndur;	/* durations 0..ndur-1 after the blank, 0: plain RNN-T */
	s32 cq;	/* Q of the LSTM cell */
	u32 emb;	/* s16 [vocab+1][hid] */
	fc lstm[2];	/* [input, h] -> 4 x hid in Q11 */
	fc jenc;
	fc jpred;
	fc jout;
	layer l[24];
} hdr;
_Static_assert(sizeof(hdr) == 10476, "hdr");
