# SPDX-License-Identifier: GPL-3.0-or-later
"""ref.py PROMPT OUT.ppm [chip]: SDXS-512 (one step) in numpy, one process, about 2 GB. chip: with the arithmetic of the NPU (weights of 8 bits, one scale a result; inputs of 8 bits, one scale a channel, 16-bit results)"""
import numpy as np, json, struct, sys, time, re, os, functools
D = os.environ.get('SDXS', '/Users/taras/vibeos/build-pic/sdxs/')
class Safe:
    def __init__(s, p): s.m = np.memmap(p, np.uint8, 'r'); n = struct.unpack('<Q', bytes(s.m[:8]))[0]; s.h = json.loads(bytes(s.m[8:8 + n])); s.o = 8 + n
    def __getitem__(s, k): h = s.h[k]; a, b = h['data_offsets']; return np.frombuffer(s.m[s.o + a:s.o + b], np.float32).reshape(h['shape'])
    def __contains__(s, k): return k in s.h
U = Safe(D + 'unet/diffusion_pytorch_model.safetensors') if os.path.exists(D + 'unet/diffusion_pytorch_model.safetensors') else None
V = Safe(D + 'vae/diffusion_pytorch_model.safetensors'); T = Safe(D + 'text_encoder/model.safetensors')
CHIP = None; REC = None; BITS = 8
# ---- text
def tokens(text):
    v = json.load(open(D + 'tokenizer/vocab.json')); m = [tuple(l.split()) for l in open(D + 'tokenizer/merges.txt', encoding='utf8').read().split('\n')[1:49152 - 256 - 2 + 1]]; rank = {p: i for i, p in enumerate(m)}
    bs = list(range(33, 127)) + list(range(161, 173)) + list(range(174, 256)); cs = bs[:]; n = 0
    for b in range(256):
        if b not in bs: bs.append(b); cs.append(256 + n); n += 1
    enc = dict(zip(bs, map(chr, cs))); out = [49406]
    for w in re.findall(r"'s|'t|'re|'ve|'m|'ll|'d|[^\W\d_]+|\d|[^\s\w]+|_+", re.sub(r'\s+', ' ', text.strip().lower())):
        w = [enc[b] for b in w.encode()]; w[-1] += '</w>'
        while len(w) > 1:
            r, i = min((rank.get((w[i], w[i + 1]), 1 << 30), i) for i in range(len(w) - 1))
            if r == 1 << 30: break
            p = (w[i], w[i + 1]); j = 0; x = []
            while j < len(w):
                if j + 1 < len(w) and (w[j], w[j + 1]) == p: x.append(w[j] + w[j + 1]); j += 2
                else: x.append(w[j]); j += 1
            w = x
        out += [v[a] for a in w]
    return (out[:76] + [49407] * 77)[:77]
def ln(x, w, b, eps=1e-5): m = x.mean(-1, keepdims=True); return (x - m) / np.sqrt(((x - m) ** 2).mean(-1, keepdims=True) + eps) * w + b
def soft(a): a = a - a.max(-1, keepdims=True); np.exp(a, a); a /= a.sum(-1, keepdims=True); return a
def text_encode(ids):
    p = 'text_model.'; x = T[p + 'embeddings.token_embedding.weight'][ids] + T[p + 'embeddings.position_embedding.weight']; mask = np.triu(np.full((77, 77), -1e9, np.float32), 1)
    for l in range(12):
        q = p + 'encoder.layers.%d.' % l; L = lambda n, a: a @ T[q + n + '.weight'].T + T[q + n + '.bias']; h = ln(x, T[q + 'layer_norm1.weight'], T[q + 'layer_norm1.bias'])
        k = [L('self_attn.%s_proj' % n, h).reshape(77, 12, 64).transpose(1, 0, 2) for n in 'qkv']; a = soft(k[0] @ k[1].transpose(0, 2, 1) / 8 + mask) @ k[2]; x = x + L('self_attn.out_proj', a.transpose(1, 0, 2).reshape(77, 768))
        h = L('mlp.fc1', ln(x, T[q + 'layer_norm2.weight'], T[q + 'layer_norm2.bias'])); x = x + L('mlp.fc2', h / (1 + np.exp(-1.702 * h)))
    return ln(x, T[p + 'final_layer_norm.weight'], T[p + 'final_layer_norm.bias'])
# ---- products: a[C][...] and w[N][C]; with CHIP as the processor computes them
def quantw(w):		# one scale a result
    m = np.abs(w).max(1, keepdims=True) / (2 ** (BITS - 1) - 1); m[m == 0] = 1; return np.rint(w / m) * m
def prod(name, w, a):	# w[N][C*k*k], a[P][C*k*k] -> [P][N]
    return a @ w.T
def act8(name, x, axis):
    """inputs in 8 bits, one scale a channel, from the largest value seen in the pictures of the calibration (REC), else of this one"""
    ax = tuple(i for i in range(x.ndim) if i != axis); m = np.abs(x).max(ax)
    if REC is not None: REC[name] = np.maximum(REC.get(name, 0), m)
    if CHIP is None: return x
    s = CHIP.get(name, m) if isinstance(CHIP, dict) else m; s = np.maximum(s, 1e-6) / 127; sh = [1] * x.ndim; sh[axis] = -1; s = s.reshape(sh).astype(np.float32); return np.clip(np.rint(x / s), -127, 127) * s
@functools.lru_cache(None)
def weight(src, name): w = src[name]; w = w.reshape(len(w), -1); return quantw(w) if CHIP is not None else w
MACS = {}
def conv(S, n, x, k=3, stride=1):
    C, H, W = x.shape; x = act8(n, x, 0); w = weight(S, n + '.weight'); MACS[n] = w.size * H * W // stride ** 2
    if k == 1: y = w @ x.reshape(C, -1)
    else:
        p = np.zeros((C, H + 2, W + 2), np.float32); p[:, 1:-1, 1:-1] = x; y = 0; w3 = w.reshape(-1, C, 9)
        oh, ow = (H + stride - 1) // stride, (W + stride - 1) // stride; y = np.zeros((len(w), oh * ow), np.float32)
        for j in range(9): y += w3[:, :, j] @ p[:, j // 3:j // 3 + H:stride, j % 3:j % 3 + W:stride].reshape(C, -1)
        H, W = oh, ow
    if n + '.bias' in S: y = y + S[n + '.bias'][:, None]
    return y.reshape(-1, H, W)
def lin(S, n, x):
    x = act8(n, x, x.ndim - 1); MACS[n] = S.h[n + '.weight']['shape'][0] * S.h[n + '.weight']['shape'][1] * len(x); y = x @ weight(S, n + '.weight').T
    return y + S[n + '.bias'] if n + '.bias' in S else y
def gn(S, n, x, eps=1e-5): C, H, W = x.shape; g = x.reshape(32, -1); m = g.mean(1, keepdims=True); v = ((g - m) ** 2).mean(1, keepdims=True); return ((g - m) / np.sqrt(v + eps)).reshape(C, H, W) * S[n + '.weight'][:, None, None] + S[n + '.bias'][:, None, None]
def silu(x): return x / (1 + np.exp(-x))
def erf(x): s = np.sign(x); x = np.abs(x); t = 1 / (1 + .3275911 * x); return s * (1 - ((((1.061405429 * t - 1.453152027) * t + 1.421413741) * t - .284496736) * t + .254829592) * t * np.exp(-x * x))
def gelu(x): return x * .5 * (1 + erf(x / np.sqrt(2)))
def res(n, x, temb):
    h = conv(U, n + '.conv1', silu(gn(U, n + '.norm1', x))) + (U[n + '.time_emb_proj.weight'] @ silu(temb) + U[n + '.time_emb_proj.bias'])[:, None, None]
    h = conv(U, n + '.conv2', silu(gn(U, n + '.norm2', h))); return h + (conv(U, n + '.conv_shortcut', x, 1) if n + '.conv_shortcut.weight' in U else x)
def attn(n, x, c):
    q, k, v = lin(U, n + '.to_q', x), lin(U, n + '.to_k', c), lin(U, n + '.to_v', c); d = q.shape[1] // 8; f = lambda a: a.reshape(len(a), 8, d).transpose(1, 0, 2); q, k, v = f(q), f(k), f(v)
    return lin(U, n + '.to_out.0', (soft(q @ k.transpose(0, 2, 1) * d ** -.5) @ v).transpose(1, 0, 2).reshape(len(x), -1))
def trans(n, x, ctx):
    C, H, W = x.shape; h = conv(U, n + '.proj_in', gn(U, n + '.norm', x, 1e-6), 1).reshape(C, -1).T; b = n + '.transformer_blocks.0.'; N = lambda i, h: ln(h, U[b + 'norm%d.weight' % i], U[b + 'norm%d.bias' % i])
    a = N(1, h); h = h + attn(b + 'attn1', a, a); h = h + attn(b + 'attn2', N(2, h), ctx); f = lin(U, b + 'ff.net.0.proj', N(3, h)); g = f.shape[1] // 2; h = h + lin(U, b + 'ff.net.2', f[:, :g] * gelu(f[:, g:]))
    return conv(U, n + '.proj_out', h.T.reshape(C, H, W), 1) + x
def unet(x, ctx, t=999.):
    e = np.exp(-np.log(10000) * np.arange(160) / 160) * t; e = np.concatenate([np.cos(e), np.sin(e)]).astype(np.float32); L = lambda n, a: U[n + '.weight'] @ a + U[n + '.bias']; temb = L('time_embedding.linear_2', silu(L('time_embedding.linear_1', e)))
    x = conv(U, 'conv_in', x); s = [x]
    for i in range(3):
        b = 'down_blocks.%d.' % i; x = res(b + 'resnets.0', x, temb); x = trans(b + 'attentions.0', x, ctx) if i else x; s.append(x)
        if i < 2: x = conv(U, b + 'downsamplers.0.conv', x, 3, 2); s.append(x)
    for i in range(3):
        b = 'up_blocks.%d.' % i
        for j in range(2): x = res(b + 'resnets.%d' % j, np.concatenate([x, s.pop()]), temb); x = trans(b + 'attentions.%d' % j, x, ctx) if i < 2 else x
        if i < 2: x = conv(U, b + 'upsamplers.0.conv', x.repeat(2, 1).repeat(2, 2))
    return conv(U, 'conv_out', silu(gn(U, 'conv_norm_out', x)))
def decode(z):
    r = lambda x: np.maximum(x, 0); L = lambda i, x: conv(V, 'decoder.layers.%d' % i, x)
    def block(i, x): p = 'decoder.layers.%d.conv.' % i; return r(conv(V, p + '4', r(conv(V, p + '2', r(conv(V, p + '0', x))))) + x)
    x = r(L(0, np.tanh(z / 3) * 3))
    for i in range(2, 5): x = block(i, x)
    for u in (6, 11, 16):
        x = L(u, x.repeat(2, 1).repeat(2, 2))
        for i in (range(u + 1, u + 4) if u < 16 else (17,)): x = block(i, x)
    return L(18, x)
AC = np.cumprod(1 - np.linspace(.00085 ** .5, .012 ** .5, 1000, dtype=np.float64) ** 2); SIGMA = float(((1 - AC[-1]) / AC[-1]) ** .5)
def noise(seed): return np.random.default_rng(seed).standard_normal((4, 64, 64)).astype(np.float32)
def latent(ctx, seed): n = noise(seed) * SIGMA; return n - SIGMA * unet(n / np.float32((SIGMA ** 2 + 1) ** .5), ctx)
def picture(z): return (np.clip(decode(z.astype(np.float32)), 0, 1) * 255 + .5).astype(np.uint8).transpose(1, 2, 0)
def save(p, a): open(p, 'wb').write(b'P6 %d %d 255\n' % (a.shape[1], a.shape[0]) + a.tobytes())
if __name__ == '__main__':
    t = time.time(); ids = tokens(sys.argv[1]); print(ids[:20]); ctx = text_encode(ids); print('text %.1f s' % (time.time() - t)); t = time.time()
    if len(sys.argv) > 3: CHIP = True
    z = latent(ctx, 42); print('network %.1f s, %.1f G products; latent mean %.3f std %.3f' % (time.time() - t, sum(MACS.values()) / 1e9, z.mean(), z.std())); t = time.time(); save(sys.argv[2], picture(z)); print('decoder %.1f s, all %.1f G' % (time.time() - t, sum(MACS.values()) / 1e9))
