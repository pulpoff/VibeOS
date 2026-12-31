/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HEAR_H
#define HEAR_H
/* model.onnx (tokens.txt beside it) -> the hearing engine's file */
void hear_convert(const char *tables, const char *from, const char *to);
/* tables/hear.f32: the largest value of each inner quantity: H_FRONT numbers, then H_LAYER for each layer, then one more H_X */
enum { H_C0, H_C2, H_C3, H_C5, H_C6, H_HEAD, H_FRONT = 8, H_X = 0, H_N1, H_A1, H_N2, H_Q, H_K, H_V, H_AV, H_N3, H_GLU, H_DW, H_N4, H_A2, H_LAYER = 16 };
#define H_NAMES { "c0", "c2", "c3", "c5", "c6", "head" }, { "x", "n1", "a1", "n2", "q", "k", "v", "av", "n3", "glu", "dw", "n4", "a2" }
#endif
