# SPDX-License-Identifier: GPL-3.0-or-later
# hear_round.py in.bin out.bin S1 S2 RICE [layers]: weights for the NPU's streams; each rounding error is made up for by the inputs still to come (measured on calibration speech)
import sys, time, struct, numpy as np
src, dst = sys.argv[1:3]; CFG = {(1024, 4096): (160, 2), (4096, 1024): (256, 1), (1024, 1024): (128, 1), (1024, 2048): (192, 3)}; only = set(map(int, sys.argv[3].split(','))) if len(sys.argv) > 3 else None; size = 0
b = bytearray(open(src, 'rb').read()); mats = [l.split() for l in open('mats.txt')]
tap = np.memmap('tap.bin', np.uint8, 'r'); where = {}; at = 0
while at < len(tap):
    i, m, k, _ = struct.unpack('<4i', tap[at:at + 16].tobytes()); where.setdefault(i, []).append((at + 16, m, k)); at += 16 + 4 * m + m * k
v = np.arange(-128, 128); LENS = [np.where((np.where(v >= 0, 2 * v, -2 * v - 1) >> R) > 24, 4000, (np.where(v >= 0, 2 * v, -2 * v - 1) >> R) + 1 + R).astype(np.int32) for R in range(4)]
def moments(i, K):       # sums over the recorded frames, a piece at a time
    H = np.zeros((K, K), np.float32); m1 = np.zeros(K); n = 0; piece = []; have = 0
    for t, (o, m, k) in enumerate(where[i]):
        f = np.frombuffer(tap[o:o + 4 * m], np.float32); piece.append(np.asarray(tap[o + 4 * m:o + 4 * m + m * k]).view(np.int8).reshape(m, k).astype(np.float32) * f[:, None]); have += m
        if have > 4000 or t == len(where[i]) - 1: X = np.concatenate(piece); H += X.T @ X; m1 += X.sum(0); n += len(X); piece = []; have = 0
    return H / n, m1 / n
def bits(L, V4): N, K = L.shape; return LEN[L.astype(np.int32) + 128].reshape(N, K // V4, V4 // 4, 4).sum(2).reshape(N, -1).max(1)
def gptq(W, g, U, d):
    N, K = W.shape; W = W.copy(); Q = np.empty((N, K), np.float32); BL = 64
    for s in range(0, K, BL):
        e = min(s + BL, K); E = np.empty((N, e - s), np.float32); P = W[:, s:e]
        for i in range(s, e):
            j = i - s; q = np.clip(np.rint(P[:, j] / g), -127, 127); Q[:, i] = q; r = (P[:, j] - q * g) / d[i]; E[:, j] = r
            if j + 1 < e - s: P[:, j + 1:] -= r[:, None] * U[i, i + 1:e]
        if e < K: W[:, e:] -= E @ U[s:e, e:]
    return Q
t0 = time.time(); last = None; tot = np.zeros(3)
for l, name, i, w, mu, bi, K, N, f in mats:
    l, i, w, mu, bi, K, N, f = int(l), int(i), int(w), int(mu), int(bi), int(K), int(N), float(f)
    if only is not None and l not in only: continue
    if name not in 'kv': 
        H, mean = moments(i, K); H = H.astype(np.float64); H[np.diag_indices(K)] += (0.3 if K == 4096 else 0.03) * np.trace(H) / K
        Hi = np.linalg.inv(H)
        U = np.linalg.cholesky(Hi).T.astype(np.float32); d = np.diag(U).copy(); H = H.astype(np.float32)
    V4 = 2048 if K == 4096 else 1024; S1, RICE = CFG[K, N]; LEN = LENS[RICE]; size += N * K // V4 * 4 * S1; raw = np.frombuffer(b, np.uint8, N * K, w).reshape(N // 32, K // 4, 32, 4); W = (raw.transpose(0, 2, 1, 3).reshape(N, K).astype(np.float32) - 128); mul = np.frombuffer(b, np.int16, N, mu).astype(np.float64)
    top = np.abs(W).max(1) + 1e-6; mean_w = np.abs(W).mean(1) + 1e-6; most = np.clip((32.0 * S1 / V4 - 1 - RICE - 0.25) * (1 << RICE) * 0.5 * top / mean_w, 1, 127); R = np.empty_like(W); todo = np.arange(N)
    while len(todo): R[todo] = np.rint(W[todo] * (most[todo] / top[todo])[:, None]); todo = todo[bits(R[todo], V4) > 8 * S1]; most[todo] *= 0.97
    D = W - R * (top / most)[:, None]; e0 = np.einsum('ij,ij->', D @ H, D); p = np.einsum('ij,ij->', W @ H, W)
    most *= 0.99; Q = np.empty_like(W); todo = np.arange(N); tries = 0
    while len(todo): Q[todo] = gptq(W[todo], (top[todo] / most[todo]).astype(np.float32), U, d); todo = todo[bits(Q[todo], V4) > 8 * S1]; most[todo] *= 0.97; tries += 1
    g = (top / most).astype(np.float64); D = W - Q * g[:, None].astype(np.float32); e1 = np.einsum('ij,ij->', D @ H, D); c = mul ** 2; tot += [e0 / p, e1 / p, 1]
    ns = mul * g; r = ns.max(); struct.pack_into('<f', b, i + 20, f * r / 32767); np.frombuffer(b, np.int16, N, mu)[:] = np.rint(ns * 32767 / r); np.frombuffer(b, np.int32, N, bi)[:] += np.rint(f * mul / 32768 * (D @ mean)).astype(np.int32)
    raw[:] = (Q + 128).astype(np.uint8).reshape(N // 32, 32, K // 4, 4).transpose(0, 2, 1, 3)
    if only is not None or l % 6 == 0: print(f'{l:3d} {name:3s} error of the result: rounding {100*e0/p:.3f} %, compensated {100*e1/p:.3f} %, {tries} tries, {time.time()-t0:.1f} s', flush=True)
print('%.0f MB' % (size / 1e6), 'mean of all: rounding %.3f %%, compensated %.3f %%' % (100 * tot[0] / tot[2], 100 * tot[1] / tot[2]))
if dst != '-': open(dst, 'wb').write(b)
