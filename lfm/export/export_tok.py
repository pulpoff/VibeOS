# tok.bin: strings, hash, character classes; order.npy: output column -> token, most frequent tokens first (the drafter looks only at the front)
import json,struct,unicodedata,numpy as np,sys
R=__import__('os').environ.get('LFM_DIR','./'); t=json.load(open(R+'dl/lfm3/tokenizer.json')); v=t['model']['vocab']
b2u=list(range(33,127))+list(range(161,173))+list(range(174,256)); cs=b2u[:]; n=0
for b in range(256):
    if b not in b2u: b2u.append(b); cs.append(256+n); n+=1
u2b={chr(c):b for b,c in zip(b2u,cs)}; nt=max(max(v.values()),max(a['id'] for a in t['added_tokens']))+1; S=[b'']*nt
for k,i in v.items(): S[i]=bytes(u2b[c] for c in k)
base=len(v)
for a in t['added_tokens']: S[a['id']]=a['content'].encode(); assert a['id']>=base
f=np.load(R+'dl/lfm3-metal/token_freq_mix.npy',allow_pickle=False).astype(np.float64); f=np.pad(f,(0,max(0,nt-len(f))))[:nt]; f[base:]=f.max()*2; f[np.array([i for i in range(base) if len(S[i])==1])]+=1
# CYR: every token with a Cyrillic letter comes before place 48,000, where the drafter's list ends
_bs=list(range(33,127))+list(range(161,173))+list(range(174,256)); _u={chr(b):b for b in _bs}; _n=0
for _b in range(256):
    if _b not in _bs: _u[chr(256+_n)]=_b; _n+=1
_cut=np.sort(f)[::-1][20000]
for _k,_i in v.items():
    if _i<len(f) and any(0xd0<=_u.get(c,0)<=0xd3 for c in _k) and f[_i]<_cut: f[_i]=_cut
order=np.lexsort((np.arange(nt),-f)); np.save(R+'out/order.npy',order.astype(np.int64)); col=np.empty(nt,np.int32); col[order]=np.arange(nt)
def h(b):
    x=2166136261
    for c in b: x=((x^c)*16777619)&0xffffffff
    return x^(x>>15)
BITS=18; tab=np.full(1<<BITS,-1,np.int32); worst=0
for i in range(base):
    k=h(S[i])&((1<<BITS)-1); p=0
    while tab[k]>=0: k=(k+1)&((1<<BITS)-1); p+=1
    tab[k]=i; worst=max(worst,p)
def cl(c):
    g=unicodedata.category(chr(c)); return 1 if g[0]=='L' else 2 if g[0]=='N' else 3 if chr(c) in '\t\n\v\f\r \x85\xa0\u1680\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008\u2009\u200a\u2028\u2029\u202f\u205f\u3000' else 0
rg=[]; last=0
for c in range(0x110000):
    k=0 if 0xd800<=c<0xe000 else cl(c)
    if k!=last: rg.append(c|k<<24); last=k
off=np.zeros(nt+1,np.uint32); off[1:]=np.cumsum([len(s) for s in S])
out=struct.pack('<8I',0x314b4f54,nt,base,BITS,len(rg),int(off[-1]),0,0)+off.tobytes()+tab.tobytes()+col.tobytes()+np.array(rg,np.uint32).tobytes()+b''.join(S)
open(R+'out/tok.bin','wb').write(out); print(nt,base,'longest probe',worst,'class ranges',len(rg),len(out),'bytes; special',S[base:base+8])
