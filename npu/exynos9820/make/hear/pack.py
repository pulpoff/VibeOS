# SPDX-License-Identifier: GPL-3.0-or-later
# pack.py lang out.bin: the trained numbers and the calibrated ranges -> one flat file for the integer engine (layout: fmt.py)
import sys, os, json, math, struct; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np, model, fmt
lang, out = sys.argv[1:3]; TMAX = 384; ROOM = 1.25
m = model.Model(lang); w = {k: v.numpy().astype(np.float64) for k, v in m.w.items()}
td = {k: v.numpy().astype(np.float64) for k, v in model.TD(m, lang).w.items()}
cal = {k: v[0] for k, v in json.load(open(f"cal/{lang}.json")).items()}
D, H, L, V = m.D, m.H, m.L, m.V; K = D // H; nmel = m.fb.shape[0]; C = w["encoder.pre_encode.conv.0.weight"].shape[0]
F3 = ((nmel + 1) // 2 + 1) // 2; F3 = (F3 + 1) // 2
parts, table = [], []; pos = (fmt.size("hdr") + 127) & ~127
def put(name, a, t):
    global pos
    b = np.ascontiguousarray(a).astype(t).tobytes(); o = pos; parts.append((o, b)); table.append((name, o, len(b), {"u1": 1, "<i2": 2, "<i4": 4, "<u2": 6, "<u4": 8}[t]))
    pos = (o + len(b) + 127) & ~127; return o
def up(n, a): return (n + a - 1) // a * a
def clip(a, lo, hi, name):
    r = np.rint(a); bad = np.count_nonzero((r < lo) | (r > hi))
    if bad: print("clipped", name, bad, "of", r.size)
    return np.clip(r, lo, hi)
def unit(*names): return ROOM * max(cal[n] for n in names) / 32767
def qn(name, top=11): return min(top, int(math.floor(math.log2(32767 / (ROOM * cal[name])))))
def col8(W):                      # rows of W are output channels: symmetric 8 bit, a scale each
    s = np.abs(W).max(1) / 127; s = np.maximum(s, max(s.max() / 1024, 1e-30)); return np.clip(np.rint(W / s[:, None]), -127, 127), s
def panels(q):                    # q[n][k] -> [n/32][k/4][32][4], + 128
    n, k = q.shape; z = np.zeros((up(n, 32), up(k, 4))); z[:n, :k] = q; n, k = z.shape
    return (z.reshape(n // 32, 32, k // 4, 4).transpose(0, 2, 1, 3) + 128).astype(np.uint8)
WIDE = os.environ.get('WIDE', 'sub.out|conv3|conv6|wp')   # which products take two passes
import re
def fc(name, W, b, sin, sout):    # sout: a number or one for every output
    q, s = col8(W); n = up(len(W), 32); cf = s / np.broadcast_to(sout, s.shape); top = cf.max()
    mul = np.zeros(n); mul[:len(s)] = np.minimum(np.maximum(np.rint(cf / top * 32768), 1), 32767)
    bias = np.zeros(n); bias[:len(s)] = (b if b is not None else 0) / np.broadcast_to(sout, s.shape)
    return dict(w=put(name + ".w", panels(q), "u1"), mul=put(name + ".mul", mul, "<i2"), bias=put(name + ".bias", np.rint(bias), "<i4"), k=up(W.shape[1], 4), n=n, f=sin * top, wide=int(bool(re.search(WIDE, name))))
def norm(name, sin, sout):
    g, b = w[name + ".weight"] / (1024 * sout), w[name + ".bias"] / sout
    sh = min(14, int(math.floor(math.log2(32767 / np.abs(g).max())))); return dict(g=put(name + ".g", np.rint(g * 2.0 ** sh), "<i2"), b=put(name + ".b", np.rint(b), "<i4"), eps=1e-5 / sin ** 2, sh=sh)
def dw(name, W, b, sin, sout):    # W[9][C]
    W, b = W * sin / sout, b / sout
    sh = min(15, int(math.floor(math.log2(32767 / np.abs(W).max()))), int(math.floor(math.log2((2.0 ** 31 - 2 ** 16) / (np.abs(W).sum(0) * 32767 + np.abs(b) + 1).max()))))
    return dict(w=put(name + ".w", np.rint(W * 2.0 ** sh), "<i2"), b=put(name + ".b", clip(b * 2.0 ** sh + 2.0 ** sh / 2, -2 ** 31, 2 ** 31 - 1, name), "<i4"), sh=sh)
h = dict(magic=struct.unpack("<I", b"STT2")[0], D=D, H=H, L=L, nmel=nmel, C=C, vocab=V, tmax=TMAX, P=up(2 * TMAX, 32))
# constant tables
win = m.win.numpy().astype(np.float64); h["win"] = put("win", clip(win * 2 ** 31, 0, 2 ** 31 - 1, "") , "<i4")
a = 2 * np.pi * np.arange(256) / 512; h["tw"] = put("tw", np.clip(np.rint(np.stack([np.cos(a), -np.sin(a)], 1) * 2 ** 31), -2 ** 31, 2 ** 31 - 1), "<i4")
h["rev"] = put("rev", np.array([int(format(i, "08b")[::-1], 2) for i in range(256)]), "u1")
band, mw = [], []
for r in m.fb.numpy().astype(np.float64):
    nz = np.nonzero(r)[0]; k0, n = (nz[0], nz[-1] - nz[0] + 1) if len(nz) else (0, 0); band += [k0, n]; mw += list(r[k0:k0 + n]); assert r.sum() < 1 / 16
h["band"] = put("band", np.array(band), "<u2"); h["melw"] = put("melw", np.rint(np.array(mw) * 2.0 ** 35), "<i4")
def tab(name, f, x): t = np.rint(f(x)); return put(name, np.concatenate([t[:256], np.diff(t)]), "<i2")
h["lg"] = tab("log2", lambda x: 1024 * np.log2(1 + x / 256), np.arange(257.0))
h["sig"] = tab("sigmoid", lambda x: np.minimum(32768 / (1 + np.exp(-x)), 32767), (np.arange(257.0) - 128) / 8)
h["ex"] = tab("exp", lambda x: np.minimum(32768 * np.exp(-x), 32767), np.arange(257.0) / 16)
P = [p.replace("\u2581", " ").encode() for p in m.pieces]; h["pieces"] = put("pieces", np.cumsum([0] + [len(p) for p in P]), "<u4"); h["text"] = put("text", np.frombuffer(b"".join(P), np.uint8), "u1")
# subsampling
p = "encoder.pre_encode."; g = lambda i: (w[f"{p}conv.{i}.weight"], w[f"{p}conv.{i}.bias"]); sc = {i: unit(f"{p}conv.{i}") for i in (0, 2, 3, 5, 6)}
for f, i, sin in (("s0", 0, 1 / 2048), ("s2", 2, sc[0]), ("s5", 5, sc[3])): W, b = g(i); h[f] = dw(f"conv{i}", W.reshape(C, 9).T, b, sin, sc[i])
for f, i, sin in (("s3", 3, sc[2]), ("s6", 6, sc[5])): W, b = g(i); h[f] = fc(f"conv{i}", W[:, :, 0, 0], b, sin, sc[i])
def res(l):                       # the residual stream of layer l keeps one unit
    q = f"encoder.layers.{l}."; return unit(q + "r1", q + "r2", q + "r3", q + "r4", "x0" if l == 0 else f"encoder.layers.{l - 1}.norm_out") if l < L else unit("head@in")
W = w[p + "out.weight"].reshape(D, C, F3).transpose(0, 2, 1).reshape(D, -1); h["so"] = fc("sub.out", W, w[p + "out.bias"], sc[6], res(0) / m.xscale)
# layers
def lin(n, conv=False): W = w[n + ".weight"]; return (W[:, :, 0] if conv else W), w.get(n + ".bias")
at = np.arange(TMAX - 1, -TMAX - 1, -1.0)[:, None]; div = np.exp(np.arange(0, D, 2) * -(math.log(10000.0) / D)); pe = np.zeros((2 * TMAX, D)); pe[:, 0::2] = np.sin(at * div); pe[:, 1::2] = np.cos(at * div); pe[-1] = 0
h["l"] = []
for l in range(L):
    n = f"encoder.layers.{l}."; a = n + "self_attn."; c = n + "conv."; r = res(l); o = {}; u = lambda x: unit(n + x)
    def ff(i):
        s = u(f"norm_feed_forward{i}"); q = qn(n + f"feed_forward{i}.linear1"); W, b = lin(n + f"feed_forward{i}.linear2")
        return norm(n + f"norm_feed_forward{i}", r, s), fc(n + f"ff{i}a", *lin(n + f"feed_forward{i}.linear1"), s, 2.0 ** -q), fc(n + f"ff{i}b", W, b, 2.0 ** -q, 2 * r), 11 - q
    o["n1"], o["f1a"], o["f1b"], o["sh1"] = ff(1); o["n4"], o["f2a"], o["f2b"], o["sh2"] = ff(2)
    s = u("norm_self_att"); sq = unit(a + "linear_q", a + "qu", a + "qv"); sk = unit(a + "linear_k"); sv = unit(a + "linear_v"); sa = unit(a + "av")
    o["n2"] = norm(n + "norm_self_att", r, s)
    for f, t in (("q", sq), ("k", sk), ("v", sv)): o[f] = fc(a + f, *lin(a + "linear_" + f), s, t)
    o["o"] = fc(a + "o", *lin(a + "linear_out"), sa, r)
    o["bu"] = put(a + "u", np.rint(w[a + "pos_bias_u"].reshape(-1) / sq), "<i2"); o["bv"] = put(a + "v", np.rint(w[a + "pos_bias_v"].reshape(-1) / sq), "<i2")
    T = (pe @ w[a + "linear_pos.weight"].T).reshape(-1, H, K).transpose(1, 0, 2)   # head, position, K
    sp = np.maximum(np.abs(T).max(2) / 127, 1e-30); top = sp.max(); q = np.rint(T / sp[:, :, None])
    o["pos"] = put(a + "pos", np.stack([panels(x) for x in q]), "u1"); o["pmul"] = put(a + "pmul", np.minimum(np.rint(sp / top * 32768), 32767), "<i2")
    o["fac"] = sq * sk / math.sqrt(K) * 16; o["fbd"] = sq * top / math.sqrt(K) * 16; o["fav"] = sv / sa
    for f in ('wq', 'wp'): o[f] = int(bool(re.search(WIDE, n + f)))
    s = u("norm_conv"); sg = unit(c + "glu_a"); q = qn(c + "bn")
    o["n3"] = norm(n + "norm_conv", r, s); W, b = lin(c + "pointwise_conv1", True); o["c1"] = fc(c + "pw1", W, b, s, np.r_[np.full(D, sg), np.full(D, 1 / 2048)])
    B = c + "batch_norm."; G = w[B + "weight"] / np.sqrt(w[B + "running_var"] + 1e-5); db = w.get(c + "depthwise_conv.bias", 0)
    o["dw"] = dw(c + "dw", w[c + "depthwise_conv.weight"][:, 0].T * G, (db - w[B + "running_mean"]) * G + w[B + "bias"], sg, 2.0 ** -q); o["shc"] = 11 - q
    o["c2"] = fc(c + "pw2", *lin(c + "pointwise_conv2", True), 2.0 ** -q, r); o["n5"] = norm(n + "norm_out", r, res(l + 1)); h["l"].append(o)
# heads
sx = res(L)
if "ctc_decoder.decoder_layers.0.weight" in w: h["head"] = fc("head", *lin("ctc_decoder.decoder_layers.0", True), sx, unit("head"))
R = "decoder.prediction.dec_rnn.lstm."; hid = td["joint.pred.weight"].shape[1]; h["hid"] = hid; h["nlstm"] = sum(k.startswith(R + "weight_ih_l") for k in td)
E = td["decoder.prediction.embed.weight"].copy(); E[V] = 0; se = np.abs(E).max() / 32767; h["emb"] = put("emb", np.rint(E / se), "<i2"); h["cq"] = qn("td.cell", 12)
h["lstm"] = [fc(f"lstm{l}", np.c_[td[f"{R}weight_ih_l{l}"] * (se * 32768 if l == 0 else 1), td[f"{R}weight_hh_l{l}"]], td[f"{R}bias_ih_l{l}"] + td[f"{R}bias_hh_l{l}"], 2.0 ** -15, 1 / 2048) for l in range(h["nlstm"])]
sj = unit("td.jenc", "td.jpred", "td.jsum"); J = td["joint.joint_net.2.weight"]; h["ndur"] = len(J) - V - 1
h["jenc"] = fc("joint.enc", td["joint.enc.weight"], td["joint.enc.bias"], sx, sj); h["jpred"] = fc("joint.pred", td["joint.pred.weight"], td["joint.pred.bias"], 2.0 ** -15, sj); h["jout"] = fc("joint.out", J, td["joint.joint_net.2.bias"], sj, unit("td.jout"))
t = b"".join(struct.pack("<48sIIII", ("..." + n[-44:] if len(n) > 47 else n).encode(), o, s, y, 0) for n, o, s, y in table); h["ntens"] = len(table); h["tens"] = put("tensors", np.frombuffer(t, np.uint8), "u1"); h["size"] = pos
with open(out + ".new", "wb") as f:
    f.write(fmt.dump("hdr", h))
    for o, b in parts: f.seek(o); f.write(b)
    f.truncate(pos)
os.replace(out + ".new", out)      # never a half-written file under the final name
print(out, pos, "bytes,", len(table), "tensors")
