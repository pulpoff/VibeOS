# SPDX-License-Identifier: GPL-3.0-or-later
# model.py: float reference of NVIDIA's FastConformer "Large" with the CTC head, plain torch, no NeMo.
# tap(name, tensor) is called on every value the integer engine will hold, for calibration and comparison.
import math, wave, sys, os
import numpy as np, torch, torch.nn.functional as F
torch.set_grad_enabled(False)
HERE = os.path.dirname(os.path.abspath(__file__))
def readwav(p):
    with wave.open(p, "rb") as w:
        assert w.getframerate() == 16000 and w.getnchannels() == 1 and w.getsampwidth() == 2
        return np.frombuffer(w.readframes(w.getnframes()), "<i2")
class Model:
    def __init__(s, lang):
        import glob
        x = f"{HERE}/dl/{lang}/x"
        s.w = {k: v.float() for k, v in torch.load(f"{x}/model_weights.ckpt", map_location="cpu", weights_only=True, mmap=True).items() if not k.startswith(("decoder.", "joint."))}
        cfg = open(f"{x}/model_config.yaml", encoding="utf8").read()
        s.xscale = math.sqrt(s.w["encoder.pre_encode.out.weight"].shape[0]) if "xscaling: true" in cfg else 1.0
        s.pieces = [l.split("\t")[0] for l in open(glob.glob(f"{x}/*_tokenizer.vocab")[0], encoding="utf8").read().split("\n") if l]
        s.fb = s.w["preprocessor.featurizer.fb"].reshape(-1, 257); s.win = s.w["preprocessor.featurizer.window"]
        s.D = s.w["encoder.pre_encode.out.weight"].shape[0]; s.H = s.w["encoder.layers.0.self_attn.pos_bias_u"].shape[0]; s.V = len(s.pieces)
        s.L = 1 + max(int(k.split(".")[2]) for k in s.w if k.startswith("encoder.layers."))
        s.tap = lambda n, t: t
    def mel(s, pcm):
        x = torch.from_numpy(pcm.astype(np.float32) / 32768)
        n = len(x) // 160
        x = torch.cat([x[:1], x[1:] - 0.97 * x[:-1]])
        X = torch.stft(x, 512, 160, 400, s.win, center=True, pad_mode="constant", return_complex=True)[:, :n]
        m = torch.log(s.fb @ (X.real ** 2 + X.imag ** 2) + 2.0 ** -24)            # 80 x n
        s.tap("logmel", m.T)
        return ((m - m.mean(1, keepdim=True)) / (m.std(1, keepdim=True) + 1e-5)).T  # n x 80
    def lin(s, n, x, name=None):
        s.tap(n + "@in", x); y = F.linear(x, s.w[n + ".weight"], s.w.get(n + ".bias")); return s.tap(n, y)
    def ln(s, n, x): return s.tap(n, F.layer_norm(x, (s.D,), s.w[n + ".weight"], s.w[n + ".bias"]))
    def sub(s, m):
        w, p = s.w, "encoder.pre_encode."
        x = s.tap("mel", m)[None, None]
        def c(i, x, **k): return s.tap(f"{p}conv.{i}", F.conv2d(x, w[f"{p}conv.{i}.weight"], w[f"{p}conv.{i}.bias"], **k))
        x = F.relu(c(0, x, stride=2, padding=1))
        x = F.relu(c(3, c(2, x, stride=2, padding=1, groups=256)))
        x = F.relu(c(6, c(5, x, stride=2, padding=1, groups=256)))
        x = x[0].transpose(0, 1).flatten(1)                                       # t x (256*10), channel major
        return s.tap("x0", s.lin(p + "out", x) * s.xscale)
    def att(s, n, x):
        T, H, K = len(x), s.H, s.D // s.H; w = s.w
        q, k, v = (s.lin(f"{n}.linear_{c}", x).view(T, H, K).transpose(0, 1) for c in "qkv")
        pos = torch.arange(T - 1, -T, -1.0)[:, None]; div = torch.exp(torch.arange(0, s.D, 2) * -(math.log(10000.0) / s.D))
        pe = torch.zeros(2 * T - 1, s.D); pe[:, 0::2] = torch.sin(pos * div); pe[:, 1::2] = torch.cos(pos * div)
        P = F.linear(pe, w[n + ".linear_pos.weight"]).view(-1, H, K).transpose(0, 1)
        qu = s.tap(n + ".qu", q + w[n + ".pos_bias_u"][:, None]); qv = s.tap(n + ".qv", q + w[n + ".pos_bias_v"][:, None])
        a = s.tap(n + ".ac", qu @ k.transpose(1, 2) / math.sqrt(K))
        b = qv @ P.transpose(1, 2) / math.sqrt(K)
        i = (T - 1) - torch.arange(T)[:, None] + torch.arange(T)[None]            # rel_shift: score(i,j) uses position i-j
        b = s.tap(n + ".bd", b.gather(2, i.expand(H, T, T)))
        r = s.tap(n + ".prob", torch.softmax(s.tap(n + ".score", a + b), -1))
        return s.lin(n + ".linear_out", s.tap(n + ".av", (r @ v).transpose(0, 1).reshape(T, s.D)))
    def conv(s, n, x):
        w = s.w
        def pw(i, x):
            s.tap(f"{n}.{i}@in", x); return s.tap(f"{n}.{i}", F.linear(x, w[f"{n}.{i}.weight"][:, :, 0], w.get(f"{n}.{i}.bias")))
        y = pw("pointwise_conv1", x); a, g = y.chunk(2, -1)
        s.tap(n + ".glu_a", a); s.tap(n + ".glu_g", g)
        x = s.tap(n + ".glu", a * torch.sigmoid(g))
        x = F.conv1d(x.T[None], w[n + ".depthwise_conv.weight"], w.get(n + ".depthwise_conv.bias"), padding=4, groups=s.D)[0].T
        b = n + ".batch_norm."
        x = s.tap(n + ".bn", (x - w[b + "running_mean"]) / torch.sqrt(w[b + "running_var"] + 1e-5) * w[b + "weight"] + w[b + "bias"])
        return pw("pointwise_conv2", s.tap(n + ".swish", F.silu(x)))
    def ff(s, n, x): return s.lin(n + ".linear2", s.tap(n + ".swish", F.silu(s.lin(n + ".linear1", x))))
    def enc(s, x):
        for l in range(s.L):
            n = f"encoder.layers.{l}."
            x = s.tap(n + "r1", x + 0.5 * s.ff(n + "feed_forward1", s.ln(n + "norm_feed_forward1", x)))
            x = s.tap(n + "r2", x + s.att(n + "self_attn", s.ln(n + "norm_self_att", x)))
            x = s.tap(n + "r3", x + s.conv(n + "conv", s.ln(n + "norm_conv", x)))
            x = s.tap(n + "r4", x + 0.5 * s.ff(n + "feed_forward2", s.ln(n + "norm_feed_forward2", x)))
            x = s.ln(n + "norm_out", x)
        return x
    def head(s, x): return s.tap("head", F.linear(x, s.w["ctc_decoder.decoder_layers.0.weight"][:, :, 0], s.w["ctc_decoder.decoder_layers.0.bias"]))
    def logits(s, pcm):
        return s.head(s.tap("head@in", s.enc(s.sub(s.mel(pcm)))))
    def text(s, ids):
        o, p = [], s.V
        for i in ids:
            if i != p and i != s.V: o.append(s.pieces[i])
            p = i
        return "".join(o).replace("\u2581", " ").strip()
class TD:
    """transducer head: RNN-T, or TDT when the joint has more than vocab + 1 outputs"""
    def __init__(s, m, lang):
        s.m = m; s.w = {k: v.float() for k, v in torch.load(f"{HERE}/dl/{lang}/x/model_weights.ckpt", map_location="cpu", weights_only=True, mmap=True).items() if k.startswith(("decoder.", "joint."))}
        s.nl = sum(k.startswith("decoder.prediction.dec_rnn.lstm.weight_ih_l") for k in s.w); s.V = m.V; s.H = s.w["joint.pred.weight"].shape[1]
    def step(s, tok, st):
        w, R, tap = s.w, "decoder.prediction.dec_rnn.lstm.", s.m.tap
        x = tap("td.emb", w["decoder.prediction.embed.weight"][tok] if tok != s.V else torch.zeros(s.H)); new = []
        for l, (h, c) in enumerate(st):
            g = tap("td.gate", w[f"{R}weight_ih_l{l}"] @ x + w[f"{R}bias_ih_l{l}"] + w[f"{R}weight_hh_l{l}"] @ h + w[f"{R}bias_hh_l{l}"])
            i, f, a, o = g.chunk(4); c = tap("td.cell", torch.sigmoid(f) * c + torch.sigmoid(i) * torch.tanh(a)); h = tap("td.h", torch.sigmoid(o) * torch.tanh(c)); x = h; new.append((h, c))
        return tap("td.jpred", F.linear(x, w["joint.pred.weight"], w["joint.pred.bias"])), new
    def greedy(s, enc):
        w, V = s.w, s.V; E = s.m.tap("td.jenc", F.linear(enc, w["joint.enc.weight"], w["joint.enc.bias"])); T = len(E); out = []; t = n = 0
        p, st = s.step(V, [(torch.zeros(s.H), torch.zeros(s.H))] * s.nl)
        while t < T:
            y = s.m.tap("td.jout", F.linear(F.relu(s.m.tap("td.jsum", E[t] + p)), w["joint.joint_net.2.weight"], w["joint.joint_net.2.bias"]))
            k = int(y[:V + 1].argmax()); d = int(y[V + 1:].argmax()) if len(y) > V + 1 else int(k == V)
            if k != V: out.append(k); p, st = s.step(k, st); n += 1
            if d == 0 and (k == V or n >= 10): d = 1
            if d: n = 0
            t += d
        return out
def detok(m, ids): return "".join(m.pieces[i] for i in ids).replace("\u2581", " ").strip()
