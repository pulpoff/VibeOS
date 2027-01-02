#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""learn.py truth|orders OUT LINE: what ask.py wrote -> ../../server/lines/LINE, on a computer with numpy (15 seconds).
A straight line (logistic regression) through what LFM3 holds behind its layers, each layer brought to length one.  It is judged on what it has not seen: a kind
of question, or a language.  The likeness of any two answers is worked out once; everything else happens in a table of answers by answers."""
import re, sys, numpy as np
H = 2048; RECORD = 32 + 4 * 2 * 5 * H

def read(out):
    raw = np.memmap(out + '.inside', np.uint8, 'r'); rows = []; inside = []
    for l in open(out, encoding='utf8'):
        x = l.rstrip('\n').split('\t'); p = int(x[3 if len(x) == 4 else 4]); head = np.array(raw[p:p + 32]).view(np.int32); assert head[0] == 0x646e696d
        q = p + 32 + 20 * H * (len(x) == 6)		# orders: behind the request; truth: behind the answer
        m = np.array(raw[q:q + 20 * H]).view(np.int32).reshape(5, H).astype(np.float32); rows.append(x); inside.append(m / (np.linalg.norm(m, axis=1, keepdims=True) + 1e-9))
    return rows, np.stack(inside)
def solve(K, y, strength, steps=10):
    a = np.zeros(len(y)); b = 0.
    for _ in range(steps):
        f = K @ a + b; p = 1 / (1 + np.exp(-np.clip(f, -30, 30))); w = np.maximum(p * (1 - p), 1e-4)
        c = np.linalg.solve(K + strength * np.diag(1 / w), np.stack([f + (y - p) / w, np.ones(len(y))], 1)); b = c[:, 0].sum() / c[:, 1].sum(); a = c[:, 0] - b * c[:, 1]
    return a, b
def unseen(G, y, groups, strength):
    p = np.zeros(len(y))
    for g in set(groups):
        v = groups == g; t = ~v; K = G[np.ix_(t, t)]; c = K.mean(0); m = c.mean(); K = K - c - c[:, None] + m; s = np.trace(K) / t.sum(); a, b = solve(K / s, y[t], strength)
        Q = G[np.ix_(v, t)]; p[v] = 1 / (1 + np.exp(-np.clip((Q - Q.mean(1, keepdims=True) - c + m) / s @ a + b, -30, 30)))
    return p
def line(X, y, strength):
    mu = X.mean(0); A = (X - mu).astype(np.float64); K = A @ A.T; s = np.trace(K) / len(y); a, b = solve(K / s, y, strength); w = A.T @ a / s
    return np.append(w, b - mu @ w)

what, out, to = sys.argv[1:4]; rows, M = read(out)
if what == 'orders':
    y = np.array([float(r[0]) for r in rows]); groups = np.array([r[1] for r in rows]); layers = [3]; strength = .1
else:
    y = np.array([float(r[3] != '-' and '?' in r[5] and bool(re.search(r[3], r[5].split('?', 1)[1].lower()))) for r in rows]); groups = np.array([r[0] for r in rows]); layers = [2, 3]; strength = .1
p = unseen(sum((M[:, l] @ M[:, l].T).astype(np.float64) for l in layers), y, groups, strength)
for cut in (.3, .5, .7): print('above %.1f: %d of %d, and %d of %d that should not be' % (cut, ((p >= cut) & (y > 0)).sum(), y.sum(), ((p >= cut) & (y == 0)).sum(), (1 - y).sum()))
w = line(np.concatenate([M[:, l] for l in layers], 1), y, strength)
if what == 'truth': w = np.concatenate([np.zeros(2 * H), w[:-1], np.zeros(H), w[-1:]])
w.astype('<f4').tofile(to)
