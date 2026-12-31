# SPDX-License-Identifier: GPL-3.0-or-later
# calib.py lang: largest magnitude of every value over the calibration set -> cal/lang.json
import sys, os, json; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import torch, model
torch.set_num_threads(4); lang = sys.argv[1]; m = model.Model(lang); td = model.TD(m, lang); st = {}
def tap(n, t):
    a = t.abs().max().item(); r = t.pow(2).mean().sqrt().item()
    o = st.setdefault(n, [0, 0, 0]); o[0] = max(o[0], a); o[1] += r; o[2] += 1; return t
m.tap = tap
files = open(f"wav/{lang}_cal.tsv", encoding="utf8").readlines() if lang != "pk" else sum((open(f"wav/{x}_cal.tsv", encoding="utf8").readlines()[:25] for x in ("en", "ru")), [])
for l in files:
    x = m.enc(m.sub(m.mel(model.readwav(l.split("\t")[0])))); td.greedy(x); tap("head@in", x)
    if "ctc_decoder.decoder_layers.0.weight" in m.w: m.head(x)
os.makedirs("cal", exist_ok=True)
json.dump({k: [v[0], v[1] / v[2]] for k, v in st.items()}, open(f"cal/{lang}.json", "w"), indent=0)
