# SPDX-License-Identifier: GPL-3.0-or-later
# fmt.py: the one description of the weight file's header; writes eng/fmt.h, and pack.py fills the same structs
import struct
FC = [("w", "u32", 1, "packed weights u8 [n/32][k/4][32][4], stored + 128"), ("mul", "u32", 1, "s16 [n] column factor, Q15"), ("bias", "u32", 1, "s32 [n] in output units"), ("k", "u32", 1, "inputs, multiple of 4"), ("n", "u32", 1, "outputs, rounded up to 32"), ("f", "float", 1, "input unit x largest column scale / output unit"), ("wide", "u32", 1, "1: a second pass takes what the rounding to 8 bit left over")]
NORM = [("g", "u32", 1, "s16 [D]"), ("b", "u32", 1, "s32 [D]"), ("eps", "float", 1, "1e-5 in squared input units"), ("sh", "s32", 1, "output = (unit variance Q10 x g) >> sh, + b")]
DW = [("w", "u32", 1, "s16 [9][C]"), ("b", "u32", 1, "s32 [C], rounding included"), ("sh", "s32", 1, "")]
LAYER = [("n1", "norm", 1, ""), ("f1a", "fc", 1, "D -> 4D"), ("f1b", "fc", 1, "4D -> D, half step included"),
    ("n2", "norm", 1, ""), ("q", "fc", 1, ""), ("k", "fc", 1, ""), ("v", "fc", 1, ""), ("o", "fc", 1, ""),
    ("bu", "u32", 1, "s16 [D] pos_bias_u in q units"), ("bv", "u32", 1, "s16 [D] pos_bias_v"), ("pos", "u32", 1, "u8 [H][P/32][K/4][32][4], column c is position tmax-1-c"), ("pmul", "u32", 1, "s16 [H][P] column factors"),
    ("fac", "float", 1, "q unit x k unit / sqrt(K) x 2^12 / 256"), ("fbd", "float", 1, "q unit x largest position scale / sqrt(K) x 2^12 / 256"), ("fav", "float", 1, "v unit / output unit"),
    ("n3", "norm", 1, ""), ("c1", "fc", 1, "D -> 2D"), ("dw", "dw", 1, "batch norm folded in"), ("c2", "fc", 1, ""), ("n4", "norm", 1, ""), ("f2a", "fc", 1, ""), ("f2b", "fc", 1, ""), ("n5", "norm", 1, "its output unit is the next layer's residual unit"),
    ("sh1", "s32", 1, "11 - Q of f1a output"), ("wq", "u32", 1, "1: the attention queries take two passes"), ("wp", "u32", 1, "1: the probabilities take two passes"), ("shc", "s32", 1, "11 - Q of the batch norm"), ("sh2", "s32", 1, "11 - Q of f2a output")]
HDR = [("magic", "u32", 1, "STT2"), ("size", "u32", 1, "bytes in the file"), ("D", "u32", 1, "width"), ("H", "u32", 1, "heads"), ("L", "u32", 1, "layers"), ("nmel", "u32", 1, ""), ("C", "u32", 1, "subsampling channels"), ("vocab", "u32", 1, "pieces; the blank is number vocab"),
    ("tmax", "u32", 1, "longest input in 80 ms frames"), ("P", "u32", 1, "2 tmax rounded up to 32"), ("ntens", "u32", 1, "entries in the tensor table"), ("tens", "u32", 1, "tensor table: name[48], offset, bytes, type, 0 (for people and tests only)"),
    ("win", "u32", 1, "s32 [400] Q31"), ("tw", "u32", 1, "s32 [256][2] cos, -sin, Q31"), ("rev", "u32", 1, "u8 [256] bit reversal"), ("band", "u32", 1, "u16 [nmel][2] first bin, count"), ("melw", "u32", 1, "s32, Q35"), ("lg", "u32", 1, "s16 [512] log2 table Q10"),
    ("sig", "u32", 1, "s16 [512] sigmoid over Q11, Q15"), ("ex", "u32", 1, "s16 [512] exp(-x) over 0..16, Q15"), ("pieces", "u32", 1, "u32 [vocab+1] offsets into the text"), ("text", "u32", 1, "UTF-8"),
    ("s0", "dw", 1, "conv0: 1 -> C"), ("s2", "dw", 1, ""), ("s3", "fc", 1, ""), ("s5", "dw", 1, ""), ("s6", "fc", 1, ""), ("so", "fc", 1, "C*F -> D; inputs ordered f*C + c"), ("head", "fc", 1, "CTC, vocab + 1 outputs; k = 0: none"),
    ("hid", "u32", 1, "transducer: LSTM width, 0: none"), ("nlstm", "u32", 1, "LSTM layers"), ("ndur", "u32", 1, "durations 0..ndur-1 after the blank, 0: plain RNN-T"), ("cq", "s32", 1, "Q of the LSTM cell"), ("emb", "u32", 1, "s16 [vocab+1][hid]"), ("lstm", "fc", 2, "[input, h] -> 4 x hid in Q11"), ("jenc", "fc", 1, ""), ("jpred", "fc", 1, ""), ("jout", "fc", 1, ""),
    ("l", "layer", 24, "")]
T = {"fc": FC, "norm": NORM, "dw": DW, "layer": LAYER, "hdr": HDR}
def flat(t): return "".join({"u32": "I", "s32": "i", "float": "f"}[y] * n if y not in T else flat(y) * n for _, y, n, _ in T[t])
def size(t): return struct.calcsize("<" + flat(t))
def dump(t, v):
    o = b""
    for f, y, n, _ in T[t]:
        x = v.get(f, {} if y in T else 0); x = x if isinstance(x, list) else [x]; x = x + [{} if y in T else 0] * (n - len(x))
        for e in x: o += dump(y, e) if y in T else struct.pack("<" + {"u32": "I", "s32": "i", "float": "f"}[y], e)
    return o
if __name__ == "__main__":
    print("/* fmt.h: written by fmt.py. The weight file starts with struct hdr; every u32 that names data is a byte offset from the\n * start of the file, 128-byte aligned. Little endian. The file is mapped and used in place. */\n#pragma once\n#include \"ops.h\"")
    for t in ("fc", "norm", "dw", "layer", "hdr"):
        print("typedef struct {")
        for f, y, n, c in T[t]: print("\t%s %s%s;%s" % (y, f, "[%d]" % n if n > 1 else "", "\t/* %s */" % c if c else ""))
        print("} %s;\n_Static_assert(sizeof(%s) == %d, \"%s\");" % (t, t, size(t), t))
