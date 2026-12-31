# SPDX-License-Identifier: GPL-3.0-or-later
# Float reference of the tiny-voca voices (English, Russian): numpy only, one utterance.
# net() -> durations, prosody, filter parameters; synth() -> 24 kHz waveform.
import numpy as np, math
from weights import load
C=192;H=4;W=48;HOP=256;SR=24000
def ln(x,g,b): m=x.mean(-1,keepdims=True); return (x-m)/np.sqrt(((x-m)**2).mean(-1,keepdims=True)+1e-5)*g+b
from scipy.special import erf
def gelu(x): return 0.5*x*(1+erf(x/np.sqrt(2)))
class Voice:
    def __init__(s,lang):
        s.lang=lang; s.w=load(lang); s.tap=None
    def rec(s,n,x):
        if s.tap is not None: s.tap.setdefault(n,[]).append(np.array(x))
        return x
    def lin(s,x,n): return x@s.w[n+'.weight'].T+s.w[n+'.bias']
    def rot(s,x):                                                # x [T,H,W]
        T=x.shape[0]; inv=1/10000**(np.arange(0,W,2)/W); a=np.arange(T)[:,None]*inv[None]; c,d=np.cos(a)[:,None],np.sin(a)[:,None]
        o=np.empty_like(x); o[...,0::2]=x[...,0::2]*c-x[...,1::2]*d; o[...,1::2]=x[...,0::2]*d+x[...,1::2]*c; return o
    def block(s,x,n):
        w=s.w; T=len(x); r=lambda k,v:s.rec(n+k,v)
        r('.x0',x); y=r('.n1',ln(x,w[n+'.norm1.weight'],w[n+'.norm1.bias']))
        q=r('.qkv',s.lin(y,n+'.attention.qkv')).reshape(T,3,H,W); Q,K,V=s.rot(q[:,0]),s.rot(q[:,1]),q[:,2]
        a=np.einsum('thw,shw->hts',Q,K)/math.sqrt(W); a-=a.max(-1,keepdims=True); p=np.exp(a); p/=p.sum(-1,keepdims=True)
        z=r('.att',np.einsum('hts,shw->thw',p,V).reshape(T,C)); x=r('.x1',x+r('.ao',s.lin(z,n+'.attention.out')))
        y=r('.n2',ln(x,w[n+'.norm2.weight'],w[n+'.norm2.bias']))
        P=np.pad(y,((3,3),(0,0))); d=w[n+'.depthwise.weight'][:,0]; y=r('.dw',sum(P[k:k+T]*d[:,k] for k in range(7))+w[n+'.depthwise.bias'])
        y=r('.ge',gelu(r('.ex',s.lin(y,n+'.expand')))); return x+r('.pr',s.lin(y,n+'.project'))
    def stack(s,x,n,k):
        for i in range(k): x=s.block(x,f'{n}.blocks.{i}')
        s.rec(n+'.xe',x); return s.rec(n+'.out',ln(x,s.w[n+'.norm.weight'],s.w[n+'.norm.bias']))
    def net(s,ids,st,voice=0,speed=1.0,dur=None):
        w=s.w; ids=np.asarray(ids); st=np.asarray(st)
        h=s.stack(w['tokens.weight'][ids]+w['stress.weight'][st]+w['voices.weight'][voice],'encoder',4)
        x=h
        for k in(1,2):
            P=np.pad(x,((1,1),(0,0))); c=w[f'duration.conv{k}.weight']; T=len(x)
            x=s.rec(f'dur.c{k}',sum(P[j:j+T]@c[:,:,j].T for j in range(3))+w[f'duration.conv{k}.bias'])
            x=s.rec(f'dur.n{k}',ln(gelu(x),w[f'duration.norm{k}.weight'],w[f'duration.norm{k}.bias']))
        o=s.rec('dur.o',s.lin(x,'duration.out')); f=np.maximum(np.round(np.expm1(np.clip(o[:,0],0,math.log1p(400)))/speed),1)
        d=np.where((ids>=17)|(ids==4)|(o[:,1]>0),f,0).astype(int); own_d=d
        if dur is not None: d=np.asarray(dur)
        own=np.repeat(np.arange(len(ids)),d); off=np.concatenate([np.arange(k) for k in d]) ; D=d[own]
        rel=(off+.5)/D; x=h[own]+s.lin(np.stack([rel,1-rel,np.log1p(D)/4],-1),'frame_position')+w['frame_voices.weight'][voice]
        h=s.stack(x,'prosody_stack',2); p=s.rec('pros',s.lin(h,'prosody_head'))
        v0=43 if s.lang=='en' else 53; vow=ids[own]>=v0
        p=p.copy(); p[vow,1]=np.maximum(p[vow,1],2)
        c=np.stack([np.clip(p[:,0],-2,1.5),(p[:,1]>0)*1.,np.clip(p[:,2],-4.5,3)],-1)
        h=s.stack(h+s.lin(c,'prosody_projection'),'acoustic_stack',5)
        return dict(d=d,d0=own_d,p=p,harm=s.rec('harm',s.lin(h,'vocoder.harmonic')),noise=s.rec('noise',s.lin(h,'vocoder.noise')),own=own)
    def synth(s,r,noise=None,seed=0,pitch_shift=0.0,parts=False):
        return synth(r['p'],r['harm'],r['noise'],s.lang=='ru',noise,seed,pitch_shift,parts)

def lifter(n,first):
    a=1/(1+np.arange(first,first+n)/4.0)
    if first==0: a[0]=2
    return a
HAN=lambda n:0.5-0.5*np.cos(2*np.pi*np.arange(n)/n)
def resp(c,anti,n):
    b=np.zeros((len(c),n)); b[:,:c.shape[1]]=c
    if anti is not None: b[:,n-anti.shape[1]:]=anti[:,::-1]
    S=np.fft.rfft(b,axis=-1); return np.exp(np.clip(S.real,-14,6))*np.exp(1j*S.imag)
def frames(x,n,hop,k): x=np.pad(x,(n//2,n)); return np.stack([x[i*hop:i*hop+n] for i in range(k)])*HAN(n)
def ola(S,n,hop,L):
    y=np.fft.irfft(S,n,axis=-1)*HAN(n); o=np.zeros(len(S)*hop+2*n); g=np.zeros_like(o); w=HAN(n)**2
    for i in range(len(S)): o[i*hop:i*hop+n]+=y[i]; g[i*hop:i*hop+n]+=w
    return (o/np.maximum(g,1e-11))[n//2:n//2+L]
def rcos(f,a,b): return .5*(1+np.cos(np.pi*np.clip((f-a)/(b-a),0,1)))
def synth(p,h,n,enhance,noise=None,seed=0,pitch_shift=0.0,parts=False):
    T=len(p); L=T*HOP; lf=p[:,0]+pitch_shift
    if enhance:                                                  # single-frame pitch spikes: soft median of 3
        a=np.r_[lf[:1],lf[:-1]]; b=np.r_[lf[1:],lf[-1:]]; med=np.sort(np.stack([a,lf,b]),0)[1]; lf=med+.035*np.tanh((lf-med)/.035)
    f0=np.clip(200*np.exp(lf),50,600); kn=np.log(np.r_[f0,f0[-1:]])
    pos=np.arange(L)/HOP; i=pos.astype(int); t=pos-i; fr=np.exp(kn[i]*(1-t)+kn[i+1]*t); th=np.mod(2*np.pi*np.cumsum(fr/SR),2*np.pi)
    K=np.maximum(.47*SR/fr,1); wh=np.floor(K); den=2*np.sin(th/2); tiny=np.abs(den)<1e-7
    core=np.where(tiny,wh,np.sin((wh+.5)*th)/np.where(tiny,1,den)-.5); pul=(core+(K-wh)*np.cos((wh+1)*th))*np.sqrt(2/K)
    nz=np.random.default_rng(seed).standard_normal(L) if noise is None else noise
    # harmonic filter: 2 sub-frames per frame, envelope interpolated, one gain per sub-frame
    j=np.minimum(np.arange(2*T+3),2*T-1); a=j//2; b=np.minimum((j+1)//2,T-1); m=.5*(h[a]+h[b]); cz=m[:,:80]*lifter(80,0); cz[:,0]+=h[:,96:98].reshape(-1)[j]
    R=resp(cz,m[:,80:96]*lifter(16,1),512)
    g=n[:,32:36].copy(); vp=1/(1+np.exp(-p[:,1]))
    if enhance:
        alt=np.array([1,-1,1,-1.]); q=(g*alt).mean(-1,keepdims=True)*vp[:,None]; c=g-q*alt
        g=c+.5*np.log(np.exp(np.clip(2*g,-28,12)).mean(-1,keepdims=True)/np.exp(np.clip(2*c,-28,12)).mean(-1,keepdims=True))
    jn=np.minimum(np.arange(4*T+3),4*T-1); cn=n[jn//4,:32]*lifter(32,0); cn[:,0]+=g.reshape(-1)[jn]; RN=resp(cn,None,256)
    SP=np.fft.rfft(frames(pul,512,128,2*T+3),axis=-1)
    if enhance:                                                  # vowels keep harmonics, z-like sounds turn high buzz into noise
        fq=np.arange(257)*SR/512; M=np.abs(R)**2; lo=(fq>=80)&(fq<800); hi=(fq>=3500)&(fq<10500)
        db=10*np.log10((M[:,hi].mean(-1)+1e-12)/(M[:,lo].mean(-1)+1e-12)); sib=np.clip((db+28)/10,0,1)[:,None]; v=.5*(vp[a]+vp[b])[:,None]
        al=np.clip((1-sib)*rcos(fq,3500,6500)+sib*v*rcos(fq,1600,3200),0,1)
        vk=np.r_[vp,vp[-1:]]; dep=.45*(vk[i]*(1-t)+vk[i+1]*t); mod=(1+dep*np.cos(th))/np.sqrt(1+.5*dep**2)
        n2=np.r_[nz[:193][::-1],nz[:-193]]*np.tile([1,-1],L//2)
        SP=SP*np.sqrt(al)+np.fft.rfft(frames(n2*mod,512,128,2*T+3),axis=-1)*np.sqrt(1-al)
    hw=ola(SP*R,512,128,L); nw=ola(np.fft.rfft(frames(nz,256,64,4*T+3),axis=-1)*RN,256,64,L)
    return (hw,nw,pul) if parts else hw+nw
