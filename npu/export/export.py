# writes the engine's file from the QAD GGUF: 4-bit panels in reading order, 8-bit group scales, 16-bit norms, tables
import sys,struct,json,numpy as np; sys.path.insert(0,__import__('os').path.dirname(__import__('os').path.abspath(__file__)))
import gguf_read as G
R=__import__('os').environ.get('LFM_DIR','./'); TY='ccfcscfcscfcscfcscfcscfc'; H,I=2048,7680
kv,T=G.read(__import__('os').environ.get('LFM_GGUF',R+'dl/gguf-target/qad-q4_0.gguf')); cal=json.load(open(__import__('os').environ.get('LFM_RANGES',R+'out/ranges.json')))   # {'c':{matrix:[per group factor <=1]},'v':[..],'u':[..]}
order=np.load(R+'out/order.npy')                                  # column -> token id
f=open(sys.argv[1],'wb'); f.write(b'\0'*8192); err=[]
def put(b):
    f.write(b'\0'*(-f.tell()%128)); o=f.tell(); f.write(b); return o
def s16(x):                                                        # -> int16, real value of one unit
    x=np.asarray(x,np.float32); u=float(np.abs(x).max())/32767; return np.round(x/u).astype(np.int16),u
def panels(q,d,cin=None,cout=None,interleave=None):               # w = d*(q-8); inputs were divided by cin, outputs get times cout
    d=d.astype(np.float64)
    if cin is not None: d=d*np.asarray(cin)[None]
    N=len(q); P=-N%32
    if P: q=np.concatenate([q,np.full((P,q.shape[1]),8,np.uint8)]); d=np.concatenate([d,np.zeros((P,d.shape[1]))])
    dm=np.abs(d).max(1); u=np.where(dm>0,dm/127,1); s=np.round(d/u[:,None]).astype(np.int8); err.append(float(np.sqrt(((s*u[:,None]-d)**2).sum()/(d**2).sum())))
    e=np.where(dm>0,u,0)*(1 if cout is None else np.concatenate([np.asarray(cout),np.ones(P)])); F=e.max()/65535; M=np.round(e/F).astype(np.uint32)
    return pack(q,s,M),65536*F
def pack(q,s,M):
    N,K=q.shape; n=N//32; g=K//32
    q=q.reshape(n,32,K//8,2,4); w=(q[:,:,:,0]|(q[:,:,:,1]<<4)).transpose(0,2,1,3).reshape(n,-1)                     # [panel][vector][column][4]
    s=s.reshape(n,32,g//4,2,2).transpose(0,2,3,1,4).reshape(n,-1)                                                    # [panel][g/4][pair][column][g%2]
    return np.concatenate([M.reshape(n,32).view(np.uint8).reshape(n,-1),s.view(np.uint8),w],1)
def swept(p):                                                      # the wide matrix in the order the DSP reads it: all factors, then four sweeps over 1920 inputs: scales, weights
    K=7680; a=p[0]; n=len(a); w=a[:,128+K:].reshape(n,4,-1); return np.concatenate([a[:,:128].ravel()]+[np.concatenate([a[:,128+j*1920:128+(j+1)*1920],w[:,j]],1).ravel() for j in range(4)]),p[1]
def mat(*names): L=[G.q4(*T[n]) for n in names]; return np.concatenate([a for a,b in L]),np.concatenate([b for a,b in L])
def vec(n): return G.dense(*T[n]).reshape(-1)
layers=[]
x=np.arange(257)
v=np.round(32767/(1+np.exp(-(x-128)/8))).astype(np.int16); sigt=put(np.concatenate([v[:256],np.diff(v)]).tobytes()); expt=put(np.round(32767*np.exp(-x/16)).astype(np.int16).tobytes())
def rope(theta,rot):
    fr=theta**(-np.arange(0,128,2)/128.); fr[rot:]=0; o=[]
    for p in [64*a for a in range(128)]+list(range(64)): o.append(np.round(32767*np.concatenate([np.cos(p*fr),np.sin(p*fr)])))
    return np.array(o,np.int16)
ropet=put(np.concatenate([rope(1e6,32),rope(1e4,64)]).tobytes()); rep=lambda c:np.repeat(np.asarray(c),32)
for i,t in enumerate(TY):
    b=f'blk.{i}.'; O=[];F={}
    def norm(n,k,c=None):
        g=vec(b+n+'.weight'); a,u=s16(g if c is None else g/rep(c)); O.append(put(a.tobytes())); F[k]=u
    def m(p,k): O.append(put(p[0].tobytes())); F[k]=p[1]
    C=lambda k:cal['c'].get(f'L{i}.{k}')
    if t=='c':
        norm('attn_norm','fnorm1',C('in')); co=C('out'); cout=None if co is None else np.concatenate([np.ones(H),1/rep(co),np.ones(H)])
        m(panels(*mat(b+'shortconv.in_proj.weight'),C('in'),cout),'fm1')
        w=G.dense(*T[b+'shortconv.conv.weight']).reshape(H,7).T; u=float(np.abs(w).sum(0).max())/32700; O.append(put(np.round(w/u).astype(np.int16).tobytes())); F['ffir']=u
        m(panels(*mat(b+'shortconv.out_proj.weight'),co),'fm2')
    else:
        norm('attn_norm','fnorm1',C('q')); m(panels(*mat(*[b+f'attn_{n}.weight' for n in ('q','k','v','gate')]),C('q')),'fm1')
        qn,F['fq']=s16(vec(b+'attn_q_norm.weight')); kn,F['fk']=s16(vec(b+'attn_k_norm.weight')); O.append(put(qn.tobytes()+kn.tobytes()))
        m(panels(*mat(b+'attn_output.weight')),'fm2'); F['vunit']=cal['v'][str(i)]*2/127/65535
    norm('post_attention_norm','fnorm2'); norm('ffn_norm','fnorm3',C('w1')); c2=C('w2'); g,dg=mat(b+'ffn_gate.weight'); up,du=mat(b+'ffn_up.weight'); il=lambda a,z:np.stack([a.reshape(240,32,-1),z.reshape(240,32,-1)],1).reshape(2*I,-1)
    co=None if c2 is None else np.stack([np.ones((240,32)),(1/rep(c2)).reshape(240,32)],1).reshape(-1)
    m(panels(il(g,up),il(dg,du),C('w1'),co),'fw13'); m(swept(panels(*mat(b+'ffn_down.weight'),c2)),'fw2'); norm('post_ffw_norm','fnorm4'); F['uunit']=cal['u'][str(i)]*2/32767
    names=['fnorm1','fm1','fq','fk','fm2','fnorm2','fnorm3','fw13','fw2','fnorm4','ffir','vunit','uunit']
    layers.append(struct.pack('<II9Q13f31f',ord(t),0,*O,*[F.get(k,0.) for k in names],*[0.]*31)); print(i,t,f'{f.tell()/1e6:.0f} MB',flush=True)
fn,ff=s16(vec('output_norm.weight')); ofn=put(fn.tobytes())
t,dd,raw=T['token_embd.weight']; V=len(order); N=V+-V%32; raw=np.asarray(raw).reshape(dd[0],-1); U=np.empty(N); LOW=np.empty((N,H//2),np.uint8); se=ee=0; PB=128*(1+H//128+H//8)
put(b''); head=f.tell()
for a in range(0,N,4096):                                          # 4096 tokens at a time; 8 bits per weight as two nibbles: 16*(hi-8) + (lo-8), -136 .. 119
    e=G.dense(t,[-1,H],raw[order[a:a+4096]]); n=len(e)+-len(e)%32; e=np.concatenate([e,np.zeros((n-len(e),H),np.float32)]).reshape(-1,64,32)
    d1=np.maximum(e.max(2)/119,-e.min(2)/136); d2=np.maximum(-e.min(2)/119,e.max(2)/136); d=np.where(d1<=d2,d1,-d2)
    u=np.abs(d).max(1)/126; u[u==0]=1; s=np.where(d>0,np.ceil(d/u[:,None]-1e-9),np.floor(d/u[:,None]+1e-9)); s[s==0]=1; k=(s*u[:,None]).astype(np.float32)[:,:,None]
    w=np.clip(np.round(e/k),-136,119).astype(np.int16); se+=float(((w*k-e)**2).sum()); ee+=float((e**2).sum())
    h=(w+8)>>4; lp=(w-16*h+8).astype(np.uint8).reshape(-1,H//8,2,4); LOW[a:a+n]=(lp[:,:,0]|(lp[:,:,1]<<4)).reshape(n,-1); U[a:a+n]=np.where(np.abs(e).max((1,2))>0,u,0)
    f.write(pack((h+8).astype(np.uint8).reshape(n,H),s.astype(np.int8),np.zeros(n,np.uint32)).tobytes())
F0=U.max()/65535; M=np.round(U/F0).astype(np.uint32).reshape(-1,32); z=f.tell()
for i in range(N//32): f.seek(head+i*PB); f.write(M[i].tobytes())   # the multipliers need the largest scale of all, so they come last
f.seek(z); olo=put(LOW)
oord=put(order.astype(np.int32).tobytes()); tok=put(open(R+'out/tok.bin','rb').read()); f.write(b'\0'*(-f.tell()%4096)); n=f.tell()
hd=b'LFM3Q4\0\1'+struct.pack('<10Q',n,0,sigt,expt,ropet,ofn,head,olo,tok,oord)+struct.pack('<II4f',V,N//32,ff,65536*F0,1e-5,0)+b''.join(layers)
assert len(hd)<=8192; f.seek(0); f.write(hd); f.close()
import resource; print(f'largest memory {resource.getrusage(resource.RUSAGE_SELF).ru_maxrss/1e6:.0f} MB; file {n/1e6:.1f} MB; group scales in 8 bits: worst relative error {max(err):.4f}; output table error {np.sqrt(se/ee):.5f}')
