#!/usr/bin/env python3
# export_eye.py eye.bin picture.bmp...: LFM3-VL's vision encoder (mmproj GGUF, 16-bit floats) in the engine's form: 8-bit weights.
# A matrix: 32-bit words M[N] (output factors, 0..65535), S[N] (128 x the sum of the row), then groups of eight outputs: [K/4][8][4] bytes.
# The pictures only set how large the second factor of the feed-forward layers gets.
import sys,struct,os,numpy as np; sys.path.insert(0,__import__('os').path.dirname(__import__('os').path.abspath(__file__)))
import eye as E
from math import erf
W,CONV=E.W,E.CONV; f=open(sys.argv[1],'wb'); f.write(b'\0'*4096); at=[]; fu=[]
def put(b,u=0.):
    f.write(b'\0'*(-f.tell()%128)); at.append(f.tell()); fu.append(u); f.write(b)
def s16(x): x=np.asarray(x,np.float64).reshape(-1); u=float(np.abs(x).max())/32767; put(np.round(x/u).astype(np.int16).tobytes(),u)
def mat(w):                                                      # [N][K] floats, N a multiple of 8, K of 128
    N,K=w.shape; d=np.abs(w).max(1)/127; d[d==0]=1; q=np.round(w/d[:,None]).astype(np.int8); F=d.max()/65535; M=np.round(d/F).astype(np.uint32); S=(128*q.astype(np.int64).sum(1)).astype(np.int32)
    put(M.tobytes()+S.tobytes()+q.reshape(N//8,8,K//4,4).transpose(0,2,1,3).tobytes(),65536*F)
top=[0]*14
def see(n,x):
    return x
for p in sys.argv[2:]:                                           # range of gate * up is set by up: record it
    seen={}
    def A(n,x):
        if n.endswith('ffn_up.weight'): i=int(n.split('.')[2]); top[i]=max(top[i],float(np.abs(x@W(n).T).max()))
        return x
    E.eye(E.bmp(p),A=A)
emb=(W('v.patch_embd.weight')+W('v.patch_embd.weight.1')).reshape(1024,-1)   # a pixel p is (p - 127.5) / 127.5 = (a + 0.5) / 127.5, a = p - 128
mat(emb/127.5); put(np.round(emb.sum(1)*.5/127.5*2**20).astype(np.int32).tobytes()); s16(W('v.embedding_norm.weight'))
x=np.arange(257)
def table(g): v=np.round(32767*np.array([g((i-128)/8) for i in x])).astype(np.int16); put(np.concatenate([v[:256],np.diff(v)]).tobytes())
table(lambda t:1/(1+np.exp(-t))); table(lambda t:.5*(1+erf(t/2**.5))); put(np.round(32767*np.exp(-x/16)).astype(np.int16).tobytes())
pos=np.arange(256)[:,None]*(1/1e6**(np.arange(0,32,2)/32)); put(np.round(32767*np.concatenate([np.cos(pos),np.sin(pos)],1)).astype(np.int16).tobytes())   # [256 places][16 cos, 16 sin]
for i in range(14):
    b=f'v.blk.{i}.'; s16(W(b+'ln1.weight'))
    if CONV[i]:
        mat(W(b+'conv2d_in_proj.weight')); k=W(b+'conv2d_spatial.weight').reshape(1024,9).T; u=float(np.abs(k).sum(0).max())/32700; put(np.round(k/u).astype(np.int16).tobytes(),u); put(b''); mat(W(b+'conv2d_out_proj.weight'))
    else:
        mat(np.concatenate([W(b+f'attn_{n}.weight') for n in 'qkv'])); s16(W(b+'attn_q_norm.weight')); s16(W(b+'attn_k_norm.weight')); mat(W(b+'attn_out.weight'))
    s16(W(b+'ln2.weight')); g,p=W(b+'ffn_gate.weight'),W(b+'ffn_up.weight'); mat(np.stack([g.reshape(20,128,-1),p.reshape(20,128,-1)],1).reshape(5120,-1)); fu[-1]=fu[-1]; mat(W(b+'ffn_down.weight')); put(b'',top[i]*2/32767)
s16(W('mm.input_norm.weight')); s16(W('mm.input_norm.bias')); mat(W('mm.0.weight')); put(np.round(W('mm.0.bias')*1024).astype(np.int32).tobytes()); mat(W('mm.2.weight')); put(np.round(W('mm.2.bias')*2**20).astype(np.int32).tobytes())
end=f.tell(); f.seek(0); f.write(struct.pack('<4sIII',b'EYE1',len(at),end,sum(c<<i for i,c in enumerate(CONV)))+np.array(at,np.uint32).tobytes()+np.array(fu,np.float32).tobytes()); print(len(at),'parts %.1f MB'%(end/1e6),'conv layers',''.join('c' if c else 'a' for c in CONV),'up',['%.1f'%t for t in top])
