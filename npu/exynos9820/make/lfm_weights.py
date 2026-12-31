# SPDX-License-Identifier: GPL-3.0-or-later
# lfm_weights.py: reading LFM3's matrices: from the engine's 4-bit file (panels) and from the original 16-bit weights, both as [outputs][inputs]
import json, os, struct, numpy as np
ENGINE, RANGES, ORIGINAL = (os.environ[k] for k in ('LFM3_BIN', 'RANGES', 'SAFETENSORS'))	# export.py's lfm3.bin and ranges.json, LiquidAI's model.safetensors
H, I = 2048, 7680; TY = 'ccfcscfcscfcscfcscfcscfc'
E = np.memmap(ENGINE, np.uint8, 'r'); names = ['norm1', 'm1', 'aux', 'm2', 'norm2', 'norm3', 'w13', 'w2', 'norm4']
cal = json.load(open(RANGES))
def head(l): o = 112 + 256 * l; q = struct.unpack('<9Q', E[o + 8:o + 80].tobytes()); f = struct.unpack('<13f', E[o + 80:o + 132].tobytes()); return dict(zip(names, q)), dict(zip(['fnorm1', 'fm1', 'fq', 'fk', 'fm2', 'fnorm2', 'fnorm3', 'fw13', 'fw2', 'fnorm4'], f))
def panels(off, K, N):    # units of the panel products
    PB = 128 * (1 + K // 128 + K // 8); n = N // 32; a = np.asarray(E[off:off + n * PB]).reshape(n, PB); M = a[:, :128].copy().view(np.uint32).astype(np.float32) / 65536
    s = a[:, 128:128 + K].copy().view(np.int8).reshape(n, K // 128, 2, 32, 2).transpose(0, 3, 1, 2, 4).reshape(n, 32, K // 32).astype(np.float32)
    w = a[:, 128 + K:].reshape(n, K // 8, 32, 4).transpose(0, 2, 1, 3); q = np.stack([w & 15, w >> 4], 3).reshape(n, 32, K).astype(np.float32) - 8
    return (q.reshape(n, 32, K // 32, 32) * s[..., None] * M[:, :, None, None]).reshape(N, K)
_f = open(ORIGINAL, 'rb'); _n = struct.unpack('<Q', _f.read(8))[0]; ST = json.loads(_f.read(_n)); MM = np.memmap(ORIGINAL, np.uint8, 'r')
def orig(name): t = ST[name]; a, z = t['data_offsets']; x = np.asarray(MM[8 + _n + a:8 + _n + z]).view(np.uint16).astype(np.uint32) << 16; return x.view(np.float32).reshape(t['shape'])
rep = lambda c: np.repeat(np.asarray(c, np.float32), 32)
def original(l, k):      # in the units of the engine's file
    p = f'model.layers.{l}.'; C = lambda x: cal['c'].get(f'L{l}.{x}'); o, f = head(l); conv = TY[l] == 'c'
    if k == 'm1' and conv: W = orig(p + 'conv.in_proj.weight').copy(); ci, co = C('in'), C('out'); co = None if co is None else np.concatenate([np.ones(H), 1 / rep(co), np.ones(H)])
    elif k == 'm1': W = np.concatenate([orig(p + f'self_attn.{x}_proj.weight') for x in ('q', 'k', 'v', 'gate')]); W = np.concatenate([W, np.zeros((3104 - len(W), H), np.float32)]); ci, co = C('q'), None
    elif k == 'm2': W = orig(p + ('conv.out_proj.weight' if conv else 'self_attn.o_proj.weight')).copy(); ci, co = (C('out') if conv else None), None
    elif k == 'w13':
        a, z = orig(p + 'feed_forward.w1.weight'), orig(p + 'feed_forward.w3.weight'); W = np.stack([a.reshape(240, 32, H), z.reshape(240, 32, H)], 1).reshape(2 * I, H); c2 = C('w2'); ci = C('w1'); co = None if c2 is None else np.stack([np.ones((240, 32)), (1 / rep(c2)).reshape(240, 32)], 1).reshape(-1)
    else: W = orig(p + 'feed_forward.w2.weight').copy(); ci, co = C('w2'), None
    if ci is not None: W *= rep(ci)[None]
    if co is not None: W *= np.asarray(co, np.float32)[:, None]
    return W / f['f' + k]
DIM = lambda l, k: {'m1': (H, 3 * H if TY[l] == 'c' else 3104), 'm2': (H, H), 'w13': (H, 2 * I), 'w2': (I, H)}[k]
