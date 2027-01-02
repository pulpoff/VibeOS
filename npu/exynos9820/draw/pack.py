# SPDX-License-Identifier: GPL-3.0-or-later
"""pack.py OUT: looks at some pictures (the range of every input channel, the largest sum of every product), then writes everything for sd.c: weights of 8 bits with the inputs' scales
folded in, so that the processor needs no scale of its own for a channel"""
import numpy as np, sys, struct, time
import ref, os
EXTRA = float(os.environ.get('EXTRA', '.0625'))
from ref import U, V, T
PROMPTS = """a close-up picture of an old man standing in the rain
a red fox sitting in fresh snow, morning light, photo
a small wooden house by a lake, mountains, watercolor
portrait of a young woman with freckles, studio light
a bowl of ramen with egg and green onions, top view
a futuristic city at night, neon signs, wet streets
a cat astronaut floating in space, digital art
an oil painting of sunflowers in a blue vase
a steam train crossing a stone bridge, autumn forest
a white background with a simple black circle, minimal logo
a crowd of people at a beach, bright summer day
a dragon made of clouds over a castle at sunset
a red sports car on a mountain road
two children playing football in a park
a bride and groom dancing, film photo
an old library with tall shelves
a parrot on a branch, macro photo
a pencil sketch of a horse
a plate of sushi on a dark table
a knight in shining armor, fantasy art
a blue butterfly on a white flower
the skyline of a big city at sunrise
a wolf howling at the full moon
a cup of coffee and a croissant
a robot playing the violin, 3d render
a snowy village at christmas
a tropical beach with palm trees
a tiger walking through tall grass
a pirate ship in a storm
a field of lavender, impressionist painting
a motorcycle in front of a garage
a chess board, close-up
a hot air balloon over green hills
a woman reading a book by the window
a pizza with basil and tomatoes
a spaceship landing on mars
a cartoon elephant with a balloon
an ancient temple in the jungle
a glass of red wine, studio photo
a dog running on the beach
a wizard casting a spell, dark fantasy
a yellow taxi in the rain at night
a stained glass window with a rose
a pair of worn leather boots
a mushroom house in a forest, children's book
a soccer stadium full of people
a grandfather clock in an empty room
a hummingbird drinking nectar
a bowl of fresh fruit, still life, oil painting
a viking warrior with a beard
a desert with camels at dusk
a goldfish in a round bowl
a white cat sleeping on a sofa
a violin on a wooden floor
a waterfall in iceland, long exposure
a farmer on a tractor
an isometric tiny room, low poly
a skull with flowers, tattoo design
a lion portrait, black background
a train station full of travelers, vintage photo
a bicycle with a basket of flowers
a horse jumping over a fence
a stop sign at a crossroads
a man playing guitar on stage
a birthday cake with candles
a dinosaur in a swamp
a kitchen with sunlight, interior design
an owl at night
a poster for a jazz festival
a green apple on a white table
a castle on a hill, pixel art
a girl with an umbrella, anime style""".split('\n')
TALL = {}; MAP = {}
def spy(f):
    def g(S, n, x, *a):
        y = f(S, n, x, *a); b = S[n + '.bias'] if n + '.bias' in S else None; conv = f is conv0
        z = y if b is None else y - (b[:, None, None] if conv else b); m = np.abs(z).max((1, 2) if conv else 0); TALL[n] = np.maximum(TALL.get(n, 0), m); ks = tuple(a) + (3, 1)[len(a):]; MAP[n] = (S, x.shape[2], x.shape[1], ks[0], ks[1]) if conv else (S, {1024: 32, 256: 16, 77: 20}[len(x)], {1024: 32, 256: 16, 77: 4}[len(x)], 1, 1); return y
    return g
conv0, lin0 = ref.conv, ref.lin; ref.conv, ref.lin = spy(conv0), spy(lin0); ref.REC = {}
t0 = time.time()
def text_lin():		# the text's layers go the same way
    def enc(ids):
        p = 'text_model.'; x = T[p + 'embeddings.token_embedding.weight'][ids] + T[p + 'embeddings.position_embedding.weight']; mask = np.triu(np.full((77, 77), -1e9, np.float32), 1)
        for l in range(12):
            q = p + 'encoder.layers.%d.' % l; h = ref.ln(x, T[q + 'layer_norm1.weight'], T[q + 'layer_norm1.bias'])
            k = [ref.lin(T, q + 'self_attn.%s_proj' % n, h).reshape(77, 12, 64).transpose(1, 0, 2) for n in 'qkv']; a = ref.soft(k[0] @ k[1].transpose(0, 2, 1) / 8 + mask) @ k[2]; x = x + ref.lin(T, q + 'self_attn.out_proj', a.transpose(1, 0, 2).reshape(77, 768))
            h = ref.lin(T, q + 'mlp.fc1', ref.ln(x, T[q + 'layer_norm2.weight'], T[q + 'layer_norm2.bias'])); x = x + ref.lin(T, q + 'mlp.fc2', h / (1 + np.exp(-1.702 * h)))
        return ref.ln(x, T[p + 'final_layer_norm.weight'], T[p + 'final_layer_norm.bias'])
    return enc
enc = text_lin(); N = int(sys.argv[2]) if len(sys.argv) > 2 else len(PROMPTS)
import os, pickle
KEEP = os.environ.get('SEEN', 'seen.pkl')
if os.path.exists(KEEP): ALL, TALL, M_ = pickle.load(open(KEEP, 'rb')); MAP = {n: ((U, V, T)[m[0]],) + m[1:] for n, m in M_.items()}
else:
    ALL = []
    for i, p in enumerate(PROMPTS[:N]): ref.REC = {}; ref.decode(ref.latent(enc(ref.tokens(p)), 42 + i).astype(np.float32)); ALL.append(ref.REC); print('looked at %d, %.0f s' % (i + 1, time.time() - t0), flush=True) if i % 12 == 11 else None
    pickle.dump((ALL, TALL, {n: ([U, V, T].index(m[0]),) + m[1:] for n, m in MAP.items()}), open(KEEP, 'wb'))
# the range of every input: the highest of all pictures. Not so for the last product of each feed-forward part: its inputs are products of two signals, single ones are far larger than
# all others and no range is wide enough (a bicycle lost a wheel). The CPU adds what is beyond it (name.col: the weights, channel by channel)
ref.REC = {n: (lambda a: a.max(0))(np.stack([r[n] for r in ALL])) for n in ALL[0]}
E = np.exp(-np.log(10000) * np.arange(160) / 160) * 999.; E = np.concatenate([np.cos(E), np.sin(E)]).astype(np.float32); L = lambda n, a: U[n + '.weight'] @ a + U[n + '.bias']; temb = ref.silu(L('time_embedding.linear_2', ref.silu(L('time_embedding.linear_1', E))))
def codelen(w, k): z = np.abs(w.astype(np.int16) * 2) - (w < 0); return (z >> k) + 1 + k
out = open(sys.argv[1], 'wb'); out.write(b'SDXSPK01' + bytes(4088)); index = []; total = 0
raw = open(sys.argv[1] + '.w8', 'wb')	# the weights in whole numbers: only for making the chip's file (draw.c), not for the phone
def put8(a): at = raw.tell(); raw.write(a.tobytes()); return at
def put(a): out.seek((out.tell() + 63) // 64 * 64); at = out.tell(); out.write(a.tobytes()); return at
# ---- the text. In 8 bits it fell apart (error 0.6): a few inputs and a few weights are far larger than the rest and set the scale for all. Predict, then repair what is known to be wrong:
# the first place sees only itself, so its keys and values are always the same: a table. Inputs go in as high and low half (two maps below each other; the weights are read once); the
# one or two weights of a hundred that are too large for a row's scale are cut off, and the CPU adds the rest of them (name.fix: where each result's begin, then channel and value)
SPLIT, KNOWN = 64, dict(q_proj=.02, k_proj=.03, v_proj=.03, out_proj=.02, fc1=.03, fc2=.08); tens = []; SAW = {}; FIRST = {}; lin1 = ref.lin
import json, random; vocab = sorted(k[:-4] for k in json.load(open(ref.D + 'tokenizer/vocab.json')) if k.endswith('</w>') and k[:-4].isalpha() and k.isascii() and len(k) > 6); dice = random.Random(7)
def seelin(S, n, x): SAW.setdefault(n, []).append(x[1:len_].copy()); y = lin0(S, n, x); FIRST[n] = y[0].copy(); return y
ref.lin = seelin; ref.REC, keep_ = None, ref.REC
for p in PROMPTS + [' '.join(dice.sample(vocab, dice.randint(3, 40))) for _ in range(80)]: ids = ref.tokens(p); len_ = min(77, ids.index(49407) + 4); last = enc(ids)	# many different words; of the filling behind the sentence only a little
ref.lin, ref.REC = lin1, keep_; tens.append(('text.first', put(np.concatenate([FIRST['text_model.encoder.layers.%d.self_attn.%s_proj' % (l, x)] for l in range(12) for x in 'kv'] + [last[0]]).astype(np.float32)), 25 * 768))
for n, a in SAW.items():
    x = np.concatenate(a); w = np.array(T[n + '.weight']); N0, C0 = w.shape; b = np.abs(x); s = (np.maximum(np.quantile(b, .997, axis=0), 1e-3 * b.max()) / 127).astype(np.float32); assert (1 / s).max() < 6e4; f = w * s[None]; m = np.abs(f); u = np.quantile(m, 1 - KNOWN[n.split('.')[-1]], axis=1) / 127
    q = np.clip(np.rint(f / u[:, None]), -127, 127).astype(np.int8); more = m > 127.5 * u[:, None]; d = ((f - q * u[:, None]) / s[None]).astype(np.float16); z = np.rint(x / s); h = np.clip(np.rint(z / SPLIT), -127, 127); l = np.clip(z - SPLIT * h, -127, 127); qf = q.T.astype(np.float32)
    top = max(np.abs(h @ qf).max(), np.abs(l @ qf).max()) * 1.6; sh = max(1, int(np.ceil(np.log2(top / 32767)))); z = (np.abs(q.astype(np.int16)) * 2 - (q < 0)).reshape(N0, C0 // 4, 4); best = min((int(((z >> rk) + 1 + rk).sum(1, dtype=np.int32).max()), rk) for rk in range(2, 7)); S1 = (best[0] + 7) // 8 + 15 & ~15
    index.append((n, 20, 8, C0, N0, 1, 1, sh, best[1], S1, 1, C0, 0, put8(q), put((u * 2. ** sh).astype(np.float32)), put((1 / s).astype(np.float32)), put(np.array(T[n + '.bias'], np.float32)), put(np.arange(C0, dtype=np.int32)), 0, 0, 0, 0, 0, 0.)); total += S1 * 4 * N0
    r, c = np.nonzero(more); e = np.zeros(len(r), np.dtype([('c', '<u2'), ('v', '<f2')])); e['c'] = c; e['v'] = d[r, c]; tens.append((n + '.fix', put(np.concatenate([np.concatenate([[0], np.cumsum(more.sum(1))]).astype('<u4').view(np.uint8), e.view(np.uint8)])), len(r)))
print('text: %.2f M weights with a part for the CPU' % (sum(t[2] for t in tens[1:]) / 1e6))
for n, (S, W, H, k, stride) in MAP.items():
    if S is T or n in ('conv_in', 'conv_out'): continue
    w = S[n + '.weight']; N0, C0 = w.shape[:2]; w = w.reshape(N0, C0, k * k); how = 0; tall = TALL[n]; pin = None; pout = [0] * 4
    if 'upsamplers' in n or n in ('decoder.layers.6', 'decoder.layers.11', 'decoder.layers.16'):	# after a doubling a 3x3 kernel sees 2x2 different pixels: four merged kernels on the small map
        how = 1; W //= 2; H //= 2; z = np.zeros((4, N0, C0, 3, 3), np.float32); v = w.reshape(N0, C0, 3, 3)
        for a in range(2):
            for b_ in range(2):
                for y in range(3):
                    for x in range(3): z[2 * a + b_, :, :, (2 + a + y - 1) // 2, (2 + b_ + x - 1) // 2] += v[:, :, y, x]
                pout[2 * a + b_] = sum(1 << 3 * y + x for y in range(3) for x in range(3) if y in ((0, 1) if a == 0 else (1, 2)) and x in ((0, 1) if b_ == 0 else (1, 2)))
        w = z.reshape(4 * N0, C0, 9); tall = np.tile(tall, 4)
    if stride == 2:			# only every second result: four maps of every second pixel, each with the kernel's places that fall on it
        how = 2; W //= 2; H //= 2; z = np.zeros((N0, 4, C0, 3, 3), np.float32); v = w.reshape(N0, C0, 3, 3); pin4 = [0] * 4
        for y in range(3):
            for x in range(3): py, px = (y + 1) % 2, (x + 1) % 2; yy, xx = (0 if y == 0 else 1), (0 if x == 0 else 1); z[:, 2 * py + px, :, yy, xx] = v[:, :, y, x]; pin4[2 * py + px] |= 1 << 3 * yy + xx
        w = z.reshape(N0, 4 * C0, 9)
    s = np.maximum(ref.REC[n], 1e-6).astype(np.float32) / 127; Cs = C0
    if how == 2: s = np.tile(s, 4); C0 *= 4
    if how == 1: N0 *= 4
    b = np.array(S[n + '.bias']) if n + '.bias' in S else np.zeros(N0, np.float32)
    if how == 1 and len(b) < N0: b = np.tile(b, 4)
    if n.endswith('.conv1') and 'resnets' in n: b = b + U[n[:-5] + 'time_emb_proj.weight'] @ temb + U[n[:-5] + 'time_emb_proj.bias']
    N1 = -(-N0 // 16) * 16; f = w * s[None, :, None]; src = list(range(C0)); top = np.abs(f).max(2); times = np.ones(C0); extra = 0 if C0 < 64 else int(C0 * EXTRA) // 16 * 16
    pick = top[np.linspace(0, N0 - 1, min(N0, 192)).astype(int)]; med = None
    for _ in range(extra // 16):	# sixteen at a time: the channels that set the scale of most results, weighted by what it costs them, once more
        for _ in range(4):
            cur = pick / times; am = cur.argmax(1); med = np.median(cur, 1) if med is None else med; c = np.argsort(-np.bincount(am, cur[np.arange(len(am)), am] ** 2 / (med ** 2 + 1e-30), C0), kind='stable')[:4]; times[c] += 1; src += [int(x) for x in c]
    f = (f / times[None, :, None].astype(np.float32))[:, src]; C1 = len(src); u = np.maximum(np.abs(f).max((1, 2)), 1e-12) / 127; q = np.zeros((N1, C1, k * k), np.int8); q[:N0] = np.rint(f / u[:, None, None])
    parts = 1
    while C1 / parts > (1360 if k == 3 else 5440): parts += 1
    while C1 % parts or C1 // parts % 4: parts += 1
    Cp = C1 // parts; best = None
    if how == 2: pin = np.array([pin4[c // Cs] for c in src], np.uint16)
    hold = np.ones((N1, C1, k * k), bool)
    if how == 1: hold = np.array([[p >> j & 1 for j in range(9)] for p in pout], bool).repeat(N1 // 4, 0)[:, None, :] & hold
    if how == 2: hold = np.array([[p >> j & 1 for j in range(9)] for p in pin], bool)[None] & hold
    assert not q[~hold].any(); z = (np.abs(q.astype(np.int16)) * 2 - (q < 0)).reshape(N1, parts, Cp // 4, 4, k * k); hh = hold.reshape(N1, parts, Cp // 4, 4, k * k); nv = int(hh.sum((2, 4)).max())
    for rk in range(2, 7): m = ((z >> rk) * hh).sum((2, 4), dtype=np.int32).max() + nv * (1 + rk); best = min(best or (1 << 60, 0), (int(m), rk))
    S1 = (best[0] + 7) // 8 + 15 & ~15; big = (tall * 1.6 / u).max(); sh = max(1, int(np.ceil(np.log2(big / 32767))))
    unit = np.ones(N1, np.float32); unit[:N0] = u * 2. ** sh; bb = np.zeros(N1, np.float32); bb[:N0] = b
    index.append((n, W, H, C1, N1, k, stride, sh, best[1], S1, parts, C0, how, put8(q), put(unit), put((1 / s).astype(np.float32)), put(bb), put(np.array(src, np.int32)), put(pin) if pin is not None else 0, *pout, float(hold.mean() * 9) if how else 0.)); total += S1 * 4 * N1 * parts
for S in (U, V, T):
    for n in S.h:
        if n == '__metadata__' or n.startswith('encoder') or 'time_emb' in n or 'position_ids' in n: continue
        if any(x in n for x in ('norm', 'embeddings')): tens.append((n, put(np.array(S[n], np.float16 if 'token_embedding' in n else np.float32)), int(np.prod(S.h[n]['shape']))))
for n in MAP:
    if n.endswith('ff.net.2'): w = np.array(U[n + '.weight']).T; c = np.maximum(np.abs(w).max(1), 1e-9) / 127; tens.append((n + '.col', put(np.rint(w / c[:, None]).astype(np.int8)), w.size)); tens.append((n + '.colscale', put(c.astype(np.float32)), len(c)))
for n in ('conv_in', 'conv_out'): tens.append((n + '.weight', put(np.array(U[n + '.weight'], np.float32)), 0)); tens.append((n + '.bias', put(np.array(U[n + '.bias'], np.float32)), 0))
m_ = np.fromfile(ref.D + 'tokenizer/merges.txt', np.uint8); tens.append(('merges', put(m_), len(m_)))
at = (out.tell() + 63) // 64 * 64; out.seek(at)
for r in index: out.write(struct.pack('<96s12i6Q4H2f', r[0].encode(), *r[1:13], *r[13:24], 0.))
for r in tens: out.write(struct.pack('<96sQQ', r[0].encode(), r[1], r[2]))
out.seek(8); out.write(struct.pack('<IIQ', len(index), len(tens), at)); out.close()
print('%d products, %d other tables, %.0f MB of weights in the chip\'s code, %.0f s' % (len(index), len(tens), total / 1e6, time.time() - t0))
for r in index[:6] + index[-4:]: print(r[:11])
