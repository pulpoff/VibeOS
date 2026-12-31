#!/usr/bin/env python3
# eye.py picture.bmp out.f32 [bits]: LFM3-VL's vision encoder in floating point: the reference.  out: one row of 2048 floats per 32 x 32 pixels
import sys,struct,numpy as np; sys.path.insert(0,__import__('os').path.dirname(__import__('os').path.abspath(__file__)))
import gguf_read as G
B=__import__('os').environ.get('LFM_DIR','./')
kv,T=G.read(B+'dl/mmproj-LFM3-VL-2B-F16.gguf'); W=lambda n:G.dense(*T[n]).astype(np.float32).reshape(T[n][1])
CONV=[f'v.blk.{i}.conv2d_in_proj.weight' in T for i in range(14)]
def bmp(p):
    d=open(p,'rb').read(); o,=struct.unpack_from('<I',d,10); w,h=struct.unpack_from('<ii',d,18); n=struct.unpack_from('<H',d,28)[0]//8; s=(w*n+3)//4*4
    a=np.frombuffer(d,np.uint8,s*abs(h),o).reshape(abs(h),s)[:,:w*n].reshape(abs(h),w,n)[:,:,2::-1]; return a if h<0 else a[::-1]
def patches(a):                                                  # [y][x][rgb] -> rows of 3 x 16 x 16 in the order of the 2 x 2 blocks
    h,w=a.shape[0]//16,a.shape[1]//16; x=(a.astype(np.float32)/255-.5)/.5
    x=x.reshape(h//2,2,16,w//2,2,16,3).transpose(0,3,1,4,6,2,5).reshape(h*w,768); return x,h,w
def order(h,w):                                                  # place in the picture (row, column) of every patch
    y,x=np.mgrid[0:h,0:w]; f=lambda a:a.reshape(h//2,2,w//2,2).transpose(0,2,1,3).reshape(-1); return f(y),f(x)
rms=lambda x,g:x*g/np.sqrt((x*x).mean(-1,keepdims=True)+1e-5)
silu=lambda x:x/(1+np.exp(-np.clip(x,-60,60)))
def gelu(x):
    from math import erf
    return x*.5*(1+np.vectorize(erf,otypes=[np.float32])(x/np.sqrt(2)))
def eye(a,Q=lambda n,w:w,A=lambda n,x:x,see=None):               # Q(name, weights), A(name, inputs): what a smaller number format makes of them
    P=lambda n,x:A(n,x)@Q(n,W(n)).T
    x,h,w=patches(a); y0,x0=order(h,w); at=np.empty((h,w),int); at[y0,x0]=np.arange(h*w)
    x=x@(W('v.patch_embd.weight')+W('v.patch_embd.weight.1')).reshape(1024,-1).T; x=rms(x,W('v.embedding_norm.weight'))
    fr=1/1e6**(np.arange(0,32,2)/32); an=np.concatenate([y0[:,None]*fr,x0[:,None]*fr],1); an=np.concatenate([an,an],1); c,s=np.cos(an).astype(np.float32),np.sin(an).astype(np.float32)
    rot=lambda z:z*c[:,None]+np.concatenate([-z[...,32:],z[...,:32]],-1)*s[:,None]
    for i in range(14):
        b=f'v.blk.{i}.'; z=rms(x,W(b+'ln1.weight'))
        if CONV[i]:
            g,o,v=np.split(P(b+'conv2d_in_proj.weight',z),3,1); v=g*v; k=W(b+'conv2d_spatial.weight').reshape(1024,3,3); m=np.zeros((h+2,w+2,1024),np.float32); m[1:-1,1:-1]=v[at]
            t=sum(m[1+dy-1:1+dy-1+h,1+dx-1:1+dx-1+w]*k[:,dy,dx] for dy in range(3) for dx in range(3)); t=t[y0,x0]*o
            x=x+P(b+'conv2d_out_proj.weight',t)
        else:
            q=rot(rms(P(b+'attn_q.weight',z).reshape(-1,16,64),W(b+'attn_q_norm.weight'))); k=rot(rms(P(b+'attn_k.weight',z).reshape(-1,8,64),W(b+'attn_k_norm.weight'))); v=P(b+'attn_v.weight',z).reshape(-1,8,64); o=np.empty_like(q)
            for n in range(16):
                p=q[:,n]@k[:,n//2].T/8; p=np.exp(p-p.max(1,keepdims=True)); o[:,n]=p/p.sum(1,keepdims=True)@v[:,n//2]
            x=x+P(b+'attn_out.weight',o.reshape(-1,1024))
        z=rms(x,W(b+'ln2.weight')); x=x+P(b+'ffn_down.weight',silu(P(b+'ffn_gate.weight',z))*P(b+'ffn_up.weight',z))
        if see: see(i,x)
    z=(x-x.mean(1,keepdims=True))/np.sqrt(x.var(1,keepdims=True)+1e-6)*W('mm.input_norm.weight')+W('mm.input_norm.bias')
    z=gelu(P('mm.0.weight',z.reshape(-1,4096))+W('mm.0.bias')); return P('mm.2.weight',z)+W('mm.2.bias')
if __name__=='__main__':
    a=bmp(sys.argv[1]); f=eye(a).astype(np.float32); f.tofile(sys.argv[2]); print(a.shape,'->',f.shape,'typical size %.4f, largest %.2f'%(np.sqrt((f**2).mean()),np.abs(f).max()))
