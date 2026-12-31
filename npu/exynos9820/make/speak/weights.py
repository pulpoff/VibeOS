# SPDX-License-Identifier: GPL-3.0-or-later
import torch,numpy as np
from safetensors.numpy import load_file
import os; D=os.environ['TINY_VOCA']+'/'                                  # tinyvoca/model.safetensors (tiny-voca-ru), tinyvoca-en/tiny-voca.pt (tiny-voca)
def load(lang):
    if lang=='ru': return {k:v.astype(np.float32) for k,v in load_file(D+'tinyvoca/model.safetensors').items()}
    c=torch.load(D+'tinyvoca-en/tiny-voca.pt',map_location='cpu',weights_only=True)
    s=c.get('model',c.get('state_dict',c)) if isinstance(c,dict) else c
    return {k:v.float().numpy() for k,v in s.items() if hasattr(v,'numpy')}
if __name__=='__main__':
    a,b=load('en'),load('ru'); print(len(a),len(b),set(a)^set(b))
    for k in a: print(k,a[k].shape,b[k].shape if k in b else None, round(float(np.abs(a[k]).max()),3), round(float(np.abs(b[k]).max()),3) if k in b else '')
