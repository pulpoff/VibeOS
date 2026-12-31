# SPDX-License-Identifier: GPL-3.0-or-later
# Quantise one language (two voices) into a flat file for engine/tts.c: weights 8 bit per output, 16-bit units from calibration.
import sys,struct,math,numpy as np
import os; sys.path.insert(0,os.path.dirname(os.path.abspath(__file__)))
import front,ref,calib
from scipy.special import erf
lang=sys.argv[1]; out=sys.argv[2]; MARGIN=1.3; C=192; HDR=72+24+80+168+8+11*168; WIDE=set((sys.argv[3] if len(sys.argv)>3 else 'e*,p*,a*,esoft,psoft,asoft').split(','))   # third argument none: one pass of 8-bit rows; default: two everywhere
V=ref.Voice(lang); F=front.front(lang); V.tap={}
for i,t in enumerate(calib.EN if lang=='en' else calib.RU):
    a,s,_=front.phonemize(F,t)
    for v in(0,1): V.net(a,s,v)
MX={k:max(float(np.abs(x).max()) for x in v) for k,v in V.tap.items()}; w=V.w; buf=bytearray((HDR+127)//128*128)
U=lambda x:x*MARGIN/32767                                             # 16-bit unit for a largest magnitude x
def put(a): o=len(buf); b=np.ascontiguousarray(a).tobytes(); buf.extend(b+b'\0'*(-len(b)%128)); return o
i32=lambda x:np.clip(np.round(x),-2**31+1,2**31-1).astype(np.int32); i16=lambda x:np.clip(np.round(x),-32768,32767).astype(np.int16)
def fc(W,b,sx,so,wide=0):                                                    # W [n,k]; so: one unit or one per output
    n,k=W.shape; n32=(n+31)//32*32; k4=(k+3)//4*4; so=np.broadcast_to(np.asarray(so,float),(n,)); sw=np.maximum(np.abs(W).max(1),1e-9)/127
    q=np.zeros((n32,k4),int); q[:n,:k]=np.clip(np.round(W/sw[:,None]),-127,127); p=(q+128).astype(np.uint8).reshape(n32//32,32,k4//4,4).transpose(0,2,1,3)
    m=sw/so; pad=lambda x:np.r_[x,np.zeros(n32-n)]
    return struct.pack('<5IfI',put(p),put(i16(np.minimum(pad(m/m.max()*32768),32767))),put(i32(pad(b/so))),k4,n32,sx*m.max()/16,wide)
def norm(n,sx,so):
    g,b=w[n+'.weight']/so/1024,w[n+'.bias']; sh=min(14,math.floor(math.log2(32767/np.abs(g).max()))); return struct.pack('<IIfi',put(i16(g*2.0**sh)),put(i32(b/so)),1e-5/sx**2,sh)
def triple(n,so):
    W,b=w[n+'.weight']/4096/so,w[n+'.bias']; sh=min(15,math.floor(math.log2(32767/np.abs(W).max()))); return struct.pack('<IIi',put(i16(W.T*2.0**sh)),put(i32(b/so*2.0**sh+2.0**(sh-1))),sh)
def conv7(n,sx,so):
    D=w[n+'.weight'][:,0]*sx/so; sh=min(15,math.floor(math.log2(min(32767/np.abs(D).max(),64000/np.abs(D).sum(1).max())))); W=np.zeros((9,C)); W[1:8]=D.T*2.0**sh
    return struct.pack('<IIi',put(i16(W)),put(i32(w[n+'.bias']/so*2.0**sh+2.0**(sh-1))),sh)
def tab(f): v=i16(f(np.arange(257))); return put(np.r_[v[:256],np.diff(v.astype(int))].astype(np.int16))
def q11(m):
    s=0
    while m*1.15*2**(11-s)>32767: s+=1
    return s,2.0**(s-11)
stacks=[('encoder',4),('prosody_stack',2),('acoustic_stack',5)]
SR={n:U(max(max(MX[f'{n}.blocks.{i}.x{j}'] for i in range(k) for j in(0,1)),MX[n+'.xe'])) for n,k in stacks}
enc,pro,aco=(SR[n] for n,_ in stacks); emb=lambda n,s:put(i16(w[n+'.weight']/s))
h=[struct.pack('<IIiiii',0x32535454,0,lang=='ru',43 if lang=='en' else 53,len(w['tokens.weight']),2),struct.pack('<4I',emb('tokens',enc),emb('stress',enc),emb('voices',enc),emb('frame_voices',pro)),
   struct.pack('<II',tab(lambda i:np.minimum(32768*.5*(1+erf((i*256-32768)/2048/np.sqrt(2))),32767)),tab(lambda i:np.minimum(32768*np.exp(-i/16),32767)))]
sd=8/32767; sp=np.array([4,60,8])/32767; gh,gn=32/32767,32/32767; h.append(struct.pack('<6f',sd,*sp,gh,gn)); h+=[triple('frame_position',pro),triple('prosody_projection',aco)]
sa=U(MX['acoustic_stack.out']); d=[U(MX['dur.n1']),U(MX['dur.n2'])]; e=[q11(MX['dur.c1']),q11(MX['dur.c2'])]
h+=[norm('encoder.norm',enc,pro),norm('prosody_stack.norm',pro,aco),norm('acoustic_stack.norm',aco,sa),norm('duration.norm1',e[0][1],d[0]),norm('duration.norm2',e[1][1],d[1])]
cat=lambda k:np.concatenate([w[f'duration.conv{k}.weight'][:,:,j] for j in range(3)],1)
lif=np.r_[ref.lifter(80,0),ref.lifter(16,1)]; lif2=ref.lifter(32,0)
h+=[fc(cat(1),w['duration.conv1.bias'],pro,e[0][1]),fc(cat(2),w['duration.conv2.bias'],d[0],e[1][1]),fc(w['duration.out.weight'],w['duration.out.bias'],d[1],sd),fc(w['prosody_head.weight'],w['prosody_head.bias'],aco,sp),
    fc(w['vocoder.harmonic.weight'],w['vocoder.harmonic.bias'],sa,np.r_[1/2048/lif,gh,gh]),fc(w['vocoder.noise.weight'],w['vocoder.noise.bias'],sa,np.r_[1/2048/lif2,[gn]*4]),struct.pack('<ii',e[0][0],e[1][0])]
for n,k in stacks:
    for i in range(k):
        p=f'{n}.blocks.{i}'; sr=SR[n]; sq,sk,sv=(U(max(np.abs(x[:,j*C:j*C+C]).max() for x in V.tap[p+'.qkv'])) for j in range(3)); s1,s2,s3,s5=(U(MX[p+z]) for z in('.n1','.n2','.dw','.ge')); shl,s4=q11(MX[p+'.ex'])
        g=n[0]; L=lambda z,a,b:fc(w[f'{p}.{z}.weight'],w[f'{p}.{z}.bias'],a,b,int(g+z[:2] in WIDE or g+'*' in WIDE or g+str(i) in WIDE))
        h+=[norm(p+'.norm1',sr,s1),L('attention.qkv',s1,np.repeat([sq,sk,sv],C)),struct.pack('<f',2*sq*2*sk/math.sqrt(48)*4096/256),L('attention.out',sv,sr),norm(p+'.norm2',sr,s2),conv7(p+'.depthwise',s2,s3),L('expand',s3,s4),struct.pack('<i',shl),L('project',s4,sr),struct.pack('<I',int(g+'soft' in WIDE))]
h=bytearray(b''.join(h)); assert len(h)==HDR,(len(h),HDR); h[4:8]=struct.pack('<I',len(buf)); buf[:HDR]=h; open(out,'wb').write(buf)
print(lang,'bytes',len(buf),'residual units hold',{k:round(v*32767,1) for k,v in SR.items()},'gain column max',MX['harm'],MX['noise'])
