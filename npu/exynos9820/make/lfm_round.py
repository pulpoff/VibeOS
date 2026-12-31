# SPDX-License-Identifier: GPL-3.0-or-later
# lfm_round.py out S1:RICE[,S1:RICE...] [layers]: LFM3's original weights -> whole numbers for the NPU's streams, rounding errors made up for by later inputs. One file out.S1.bin per size
import os, sys, time; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); from lfm_weights import *
def length(RICE): v = np.arange(-128, 128); z = np.where(v >= 0, 2 * v, -2 * v - 1); q = z >> RICE; return np.where(q > 24, 4000, q + 1 + RICE).astype(np.int32)
def start(W, RICE, S1, V4): top = np.abs(W).max(1) + 1e-30; mean = np.abs(W).mean(1) + 1e-30; return top, np.clip((32.0 * S1 / V4 - 1 - RICE - 0.25) * (1 << RICE) * 0.5 * top / mean, 1, 127).astype(np.float32)
out, cfg = sys.argv[1], [tuple(map(int, c.split(':'))) for c in sys.argv[2].split(',')]; layers = list(map(int, sys.argv[3].split(','))) if len(sys.argv) > 3 else range(24)
taps = [np.memmap(f'tap{i}.bin', np.uint8, 'r') for i in range(3)]; where = {}
for tap in taps:
    at = 0
    while at + 16 <= len(tap): k, Kn, cnt = struct.unpack('<QII', tap[at:at + 16].tobytes()); where.setdefault(k, []).append((tap, at + 16, cnt)); at += 16 + cnt * Kn
def moment(key, K):
    H = np.zeros((K, K), np.float32); n = 0; p = []; have = 0; w = where[key]
    for t, (tap, o, m) in enumerate(w):
        p.append(np.asarray(tap[o:o + m * K]).view(np.int8).reshape(m, K)); have += m
        if have >= 3000 or t == len(w) - 1: X = np.concatenate(p).astype(np.float32); H += X.T @ X; n += have; p = []; have = 0
    return H / n, n
def gptq(W, g, U, d):
    N, K = W.shape; W = W.copy(); Q = np.empty((N, K), np.int8); BL = 64
    for s in range(0, K, BL):
        e = min(s + BL, K); P = W[:, s:e].T.copy(); E = np.empty_like(P)
        for j in range(e - s):
            q = np.clip(np.rint(P[j] / g), -127, 127); Q[:, s + j] = q; r = (P[j] - q * g) / d[s + j]; E[j] = r
            if j + 1 < e - s: P[j + 1:] -= U[s + j, s + j + 1:e, None] * r
        if e < K: W[:, e:] -= E.T @ U[s:e, e:]
    return Q
def used(Q, LEN, V4): N, K = Q.shape; return np.minimum(LEN, 99)[Q.astype(np.int16) + 128].reshape(N, K // V4, V4 // 4, 4).sum(2).reshape(N, -1).max(1)
items = [(head(l)[0][k], *DIM(l, k)) for l in range(24) for k in ('m1', 'm2', 'w13', 'w2')]; n = len(items); at = (16 + 32 * n + 4095) // 4096 * 4096; ents = {}; table = []
for key, K, N in items: ents[key] = at; table.append((key, K, N, at, at + N * K)); at += (N * K + 4 * N + 127) // 128 * 128
files = []
for S1, R in cfg: f = open(f'{out}.{S1}.bin', 'wb'); f.write(b'LEVELS01' + struct.pack('<II', n, 0) + b''.join(struct.pack('<QIIQQ', *e) for e in table)); f.truncate(at); files.append(f)
t0 = time.time()
for l in layers:
    for k in ('m1', 'm2', 'w13', 'w2'):
        K, N = DIM(l, k); key = head(l)[0][k]; H_, rows = moment(key, K); A = H_.astype(np.float64); A[np.diag_indices(K)] += (0.2 if K > 4000 else 0.03) * np.trace(A) / K; U = np.linalg.cholesky(np.linalg.inv(A)).T.astype(np.float32); del A; d = np.diag(U).copy(); W = original(l, k).astype(np.float32); p = np.einsum('ij,ij->', W @ H_, W); say = []
        for (S1, R), f in zip(cfg, files):
            V4 = 1920 if K == 7680 else 2048; s1 = S1 * V4 // 2048 & ~15; LEN = length(R); top, most = start(W, R, s1, V4); most = np.minimum(most * 1.02, 127); Q = np.empty((N, K), np.int8); todo = np.arange(N); tries = 0
            while len(todo): Q[todo] = gptq(W[todo], (top[todo] / most[todo]).astype(np.float32), U, d); n_ = used(Q[todo], LEN, V4); bad = n_ > 8 * s1; free = (1 + R) * V4 / 4; most[todo[bad]] *= np.minimum(0.99, 0.995 * (8 * s1 - free) / (n_[bad] - free)); todo = todo[bad]; tries += 1
            u = (top / most).astype(np.float32); D = W - Q * u[:, None]; say.append('%d: %.2f%% (%d)' % (S1, 100 * np.einsum('ij,ij->', D @ H_, D) / p, tries)); f.seek(ents[key]); f.write(Q.tobytes()); f.write(u.tobytes())
        if l % 4 == 0: print(f'{l:2d} {k:3s} {rows} rows', ' '.join(say), f'{time.time()-t0:.0f} s', flush=True)
