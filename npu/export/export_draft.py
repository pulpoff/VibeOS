# writes the drafter (DFlash2, 4-bit GGUF) in the engine's form: draft.bin.  Panels as in export.py; order of columns = order.npy
import sys,struct,numpy as np; sys.path.insert(0,__import__('os').path.dirname(__import__('os').path.abspath(__file__)))
import gguf_read as G
R=__import__('os').environ.get('LFM_DIR','./'); H,I,L=2048,6144,5
kv,T=G.read(__import__('os').environ.get('LFM_DRAFT',R+'dl/gguf-draft/dflash2-q4_0.gguf')); order=np.load(R+'out/order.npy'); f=open(sys.argv[1],'wb'); f.write(b'\0'*4096)
tapc=[float(x) for x in sys.argv[2].split(',')] if len(sys.argv)>2 else [1.]*5      # typical size of each tap: inputs are divided by it
def put(b):
    f.write(b'\0'*(-f.tell()%128)); o=f.tell(); f.write(b); return o
def s16(x): x=np.asarray(x,np.float32); u=float(np.abs(x).max())/32767; return np.round(x/u).astype(np.int16),u
def pack(q,s,M):
    N,K=q.shape; n=N//32; g=K//32
    q=q.reshape(n,32,K//8,2,4); w=(q[:,:,:,0]|(q[:,:,:,1]<<4)).transpose(0,2,1,3).reshape(n,-1); s=s.reshape(n,32,g//4,2,2).transpose(0,2,3,1,4).reshape(n,-1)
    return np.concatenate([M.reshape(n,32).view(np.uint8).reshape(n,-1),s.view(np.uint8),w],1)
def panels(q,d,cin=None):
    d=d.astype(np.float64); d=d if cin is None else d*np.asarray(cin)[None]
    dm=np.abs(d).max(1); u=np.where(dm>0,dm/127,1); s=np.round(d/u[:,None]).astype(np.int8); e=np.where(dm>0,u,0); F=e.max()/65535; M=np.round(e/F).astype(np.uint32); return pack(q,s,M),65536*F
def mat(*n): X=[G.q4(*T[k]) for k in n]; return np.concatenate([a for a,b in X]),np.concatenate([b for a,b in X])
vec=lambda n:G.dense(*T[n]).reshape(-1)
O=[];F=[]
def m(p): O.append(put(p[0].tobytes())); F.append(p[1])
def v(x): a,u=s16(x); O.append(put(a.tobytes())); F.append(u)
for n in T:
    if 'blk.0.' in n or 'blk.' not in n: print(n,T[n][0],T[n][1])
fr=1e6**(-np.arange(0,128,2)/128.); ro=[]
for p in [64*a for a in range(192)]+list(range(64)): ro.append(np.round(32767*np.concatenate([np.cos(p*fr),np.sin(p*fr)])))
O.append(put(np.array(ro,np.int16).tobytes())); F.append(1/32767)
m(panels(*mat('fc.weight'),np.repeat(tapc,H//32))); v(vec('enc.output_norm.weight'))
m(panels(*mat(*[f'blk.{i}.attn_{n}.weight' for i in range(L) for n in 'kv'])))
for i in range(L):
    b=f'blk.{i}.'
    v(vec(b+'attn_norm.weight')); m(panels(*mat(b+'attn_conv_proj.weight'))); v(vec(b+'attn_conv_base'))
    m(panels(*mat(*[b+f'attn_{n}.weight' for n in 'qkv']))); v(np.concatenate([vec(b+'attn_q_norm.weight')])); v(vec(b+'attn_k_norm.weight')); m(panels(*mat(b+'attn_output.weight')))
    v(vec(b+'ffn_norm.weight')); m(panels(*mat(b+'ffn_conv_proj.weight'))); v(vec(b+'ffn_conv_base'))
    g,dg=mat(b+'ffn_gate.weight'); u,du=mat(b+'ffn_up.weight'); il=lambda a,z:np.stack([a.reshape(I//32,32,-1),z.reshape(I//32,32,-1)],1).reshape(2*I,-1); m(panels(il(g,u),il(dg,du))); m(panels(*mat(b+'ffn_down.weight')))
v(vec('output_norm.weight')); m(panels(*mat('selector_hidden.weight')))
for n in ('selector_predecessor.weight','selector_successor.weight'):      # 256 signed bytes a token, one unit for all
    x=G.dense(*T[n]).reshape(-1,256)[order]; u=float(np.quantile(np.abs(x),.99995))/127; O.append(put(np.clip(np.round(x/u),-127,127).astype(np.int8).tobytes())); F.append(u); print(n,'unit',u,'largest',np.abs(x).max())
end=f.tell(); f.write(b'\0'*(-end%4096)); end=f.tell(); f.seek(0); f.write(b'DFL2Q4\0\1'+struct.pack('<II',len(O),end)+struct.pack(f'<{len(O)}I',*O)+struct.pack(f'<{len(F)}f',*F)); f.close(); print(len(O),'parts',f'{end/1e6:.1f} MB')
