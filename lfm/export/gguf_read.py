# minimal GGUF reader: name -> (type, dims outermost first, raw memmap slice), metadata scalars only
import numpy as np, struct
class Raw:                             # bytes of one tensor, read when asked for: a mapped file would count as this program's memory
    def __init__(s,p,o,n): s.a=(p,o,n)
    def __array__(s,dtype=None,copy=None): p,o,n=s.a; return np.fromfile(p,np.uint8,n,offset=o)
SZ={0:(1,4),1:(1,2),2:(32,18),8:(32,34),12:(256,144),14:(256,210),30:(1,2)}      # F32 F16 Q4_0 Q8_0 Q4_K Q6_K BF16: (block, bytes)
def read(path):
    m=np.memmap(path,np.uint8,'r'); o=0
    def u(f):
        nonlocal o; n=struct.calcsize('<'+f); v=struct.unpack('<'+f,m[o:o+n].tobytes())[0]; o+=n; return v
    def s():
        nonlocal o; n=u('Q'); v=m[o:o+n].tobytes().decode('utf-8','replace'); o+=n; return v
    F={0:'B',1:'b',2:'H',3:'h',4:'I',5:'i',6:'f',7:'?',10:'Q',11:'q',12:'d'}
    def val(t):
        if t==8: return s()
        if t==9:
            et=u('I'); n=u('Q'); return [val(et) for _ in range(n)]
        return u(F[t])
    assert m[:4].tobytes()==b'GGUF'; o=4; u('I'); nt=u('Q'); nk=u('Q'); kv={}
    for _ in range(nk): k=s(); kv[k]=val(u('I'))
    T=[]
    for _ in range(nt):
        n=s(); d=[u('Q') for _ in range(u('I'))]; T.append((n,d[::-1],u('I'),u('Q')))
    al=kv.get('general.alignment',32); base=(o+al-1)//al*al; out={}
    for n,d,t,off in T:
        b,z=SZ[t]; k=int(np.prod(d))//b*z; out[n]=(t,d,Raw(path,base+off,k))
    return kv,out
def q4(t,d,raw):                       # -> q (N,K) uint8 0..15, scale (N,K/32) float32;  w = d*(q-8)
    K=d[-1]; N=int(np.prod(d))//K; b=np.asarray(raw).reshape(-1,18)
    s=b[:,:2].copy().view(np.float16).astype(np.float32).reshape(N,K//32)
    return np.concatenate([b[:,2:]&15,b[:,2:]>>4],1).reshape(N,K),s
def dense(t,d,raw):
    raw=np.asarray(raw)
    if t==0: return raw.copy().view(np.float32).reshape(d)
    if t==1: return raw.copy().view(np.float16).astype(np.float32).reshape(d)
    if t==30: return (raw.copy().view(np.uint16).astype(np.uint32)<<16).view(np.float32).reshape(d)
    if t==2:
        q,s=q4(t,d,raw); return ((q.astype(np.float32)-8)*np.repeat(s,32,1)).reshape(d)
    if t==8:
        b=raw.reshape(-1,34); s=b[:,:2].copy().view(np.float16).astype(np.float32); return (b[:,2:].view(np.int8)*s).astype(np.float32).reshape(d)
    if t==14:                         # Q6_K: 256 values: 128 low nibbles.., 64 bytes of 2-bit tops, 16 int8 scales, f16 d
        b=raw.reshape(-1,210); lo,hi,sc=b[:,:128],b[:,128:192],b[:,192:208].view(np.int8).astype(np.float32); dd=b[:,208:210].copy().view(np.float16).astype(np.float32)
        q=np.empty((len(b),256),np.float32)
        for j in range(2):
            l=lo[:,64*j:64*j+64]; h=hi[:,32*j:32*j+32]
            for i in range(4):
                n=(l[:,(i&1)*32:(i&1)*32+32]>>(4 if i>1 else 0))&15; q[:,128*j+32*i:128*j+32*i+32]=(n|(((h>>(2*i))&3)<<4)).astype(np.float32)-32
        return (q*np.repeat(sc,16,1)*dd).reshape(d)
    raise ValueError(t)
