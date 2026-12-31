/* SPDX-License-Identifier: GPL-3.0-or-later */
// tts.c - integer speech synthesis (tiny-voca voices: English, Russian). One thread, no locks, no allocation
// after tts_open: the caller gives the voice file and one block of memory. tts_step() runs one block of layers per
// call, for an event loop; tts_pull() gives 256 samples (10.7 ms at 24 kHz) per call.
// All heavy work goes through ops.h, the operations of the speech-recognition engine; vector versions of those serve both.
// No maths library: the few floats use add, subtract and multiply only, so every processor makes the same samples.
#include "tts.h"
#include "voice.h"
#include "../fc.h"
#include <string.h>
#ifndef PACK                                                     // a vector build repacks the rows once per product and names what to fetch next
#define PACK(a,ld,m,k,o) (a)
#define MATMUL(a,ld,m,k,w,acc,next) matmul_s8u8(a,ld,m,k,w,acc)
#endif
typedef s8 i8; typedef s16 i16; typedef s32 i32; typedef s64 i64;
enum { C=192, H=4, HW=48, FF=640, HOP=256, RING=2048, B=256 };   // B: rows (frames) taken through a product together: a block of the NPU's
static inline i32 rnd(i32 a,i32 b){ return (i32)(((i64)a*b+16384)>>15); }
static inline i32 m31(i32 a,i32 b){ return (i32)(((i64)a*b+(1<<30))>>31); }
static inline i16 s16_(i32 x){ return x>32767?32767:x<-32768?-32768:(i16)x; }
static inline i32 up(i32 n,i32 k){ return (n+k-1)/k*k; }
static inline i32 ri(float x){ return (i32)(x<0?x-.5f:x+.5f); }
static float fexp(float x){ x=x<-80?-80:x>80?80:x; i32 i=ri(x*1.442695041f); x=x-i*.693359375f+i*2.12194440e-4f;
  return f_of((u32)(127+i)<<23)*(1+x*(1+x*(.5f+x*(.166666667f+x*(.0416666667f+x*(.00833333333f+x*.00138888889f)))))); }
static float flog(float x){ u32 b=i_of(x),d=(b-0x3f3504f3)&0xff800000u; float m=f_of(b-d),t=(m-1)*rcp(m+1),q=t*t; return ((i32)d>>23)*.693147181f+2*t*(1+q*(.333333333f+q*(.2f+q*(.142857143f+q*.111111111f)))); } // x > 0
static float ftanh(float x){ return 1-2*rcp(fexp(2*x)+1); }
static inline float lim(float x,float a,float b){ return x<a?a:x>b?b:x; }

struct env { i32 re[257],im[257],nre[129],nim[129]; float gh[2],gn[4],v; };   // log gain and phase per frequency (Q17), gains, voicing
struct synth { i32 u,n,T; u32 ph,seed; struct env e[2]; i32 pul[RING],hf[RING],nz[RING],out[RING],a[512][2],d[512][2],m[2][257]; };   // a, d, m: work area of the transforms
typedef struct { float f; i32 sum,R,e; } unit;                   // how a row became bytes: size of one step, sum, factor, shift
struct tts {
  const voice*f; const u8*b; i32 maxt,N,T,step,voice; float speed,shift; const i16*sig,*ex;
  i16*x,*h,*v,*rc,*av,*z,*y,*mk,*two; i8*a,*q8,*k8,*p8,*p9,*a2,*r8; u8*pk,*pv; i32*acc,*sc,*dur; unit*uq,*uk,*u2; float*p; i16 ids[TTS_TOKENS];
  i16 zero[C],sq[1026],cv[257],ch[257]; i32 bz[32],cs[1025],e2[257],han[512]; struct synth s;
};
// ---------------------------------------------------------------- network
#define AT(ty,o) ((const ty*)(t->b+(o)))
static i32 scale8(i32 m,i32*R){ i32 e=0; while(254<<e<m) e++; *R=(127u<<(15+e))/m; return e; }                  // m>=254 -> 127: x*R/2^(15+e)
static unit row8(const i16*x,int n,i8*a){ i32 m=maxabs_s16(x,n),R,e; m=m<254?254:m; e=scale8(m,&R); unit u={m*(1/127.f),quant_s16_s8(x,n,R,e,a),R,e}; return u; }
static rowq row(float f,i32 sum){ int r,t=split15(f,&r)-15; if(t<0){ t=0; r=32767; } rowq q={128*sum,r,t}; return q; }
static void product(struct tts*t,const fc*f,const i8*a,const unit*u,int m,i16*y,int ld,int more){   // m<=B rows of bytes times constant weights
  { float w[B]; for(int i=0;i<m;i++) w[i]=f->f*16*u[i].f; if(m>=32&&fc_run(f,a,f->k,w,m,y,ld,more)) return; }     // on the NPU; a few rows are not worth the way there
  rowq q[B]; for(int i=0;i<m;i++) q[i]=row(f->f*u[i].f,u[i].sum);
  a=PACK(a,f->k,m,f->k,t->r8); const u8*w=AT(u8,f->w); u32 pan=32*f->k;
  for(u32 c=0;c<f->n;c+=32,w+=pan){ MATMUL(a,f->k,m,f->k,w,t->acc,c+32<f->n?w+pan:0); if(!more) requant_s32_s16(t->acc,m,q,AT(s16,f->mul)+c,AT(s32,f->bias)+c,y+c,ld);
    else { requant_s32_s16(t->acc,m,q,AT(s16,f->mul)+c,t->bz,t->two,32); for(int i=0;i<m;i++) add_s16(y+i*ld+c,t->two+i*32,32,y+i*ld+c); } }
}
static void full(struct tts*t,const fc*f,const i16*x,int ldx,int m,i16*y,int ldy){
  unit u[B]; int k=f->k; for(int i=0;i<m;i++) u[i]=row8(x+i*ldx,k,t->a+i*k);
  if(f->wide) for(int i=0;i<m;i++){ t->u2[i].sum=rest_s16_s8(x+i*ldx,k,u[i].R,u[i].e,t->a+i*k,t->a2+i*k); t->u2[i].f=u[i].f*f_of((127-u[i].e)<<23); }
  product(t,f,t->a,u,m,y,ldy,0); if(f->wide) product(t,f,t->a2,t->u2,m,y,ldy,1);          // wide: a second pass with what the bytes left over
}
static void lnorm(const struct tts*t,const norm*n,const i16*x,int d,i16*y){ layernorm_s16(x,d,AT(s16,n->g),AT(s32,n->b),n->eps,n->sh,y); }
static void three(const struct tts*t,const triple*l,const float*f,i16*x){                      // x += 3 numbers (steps of 1/4096) times a 3 x C matrix
  const i16*w=AT(s16,l->w); const i32*b=AT(s32,l->b); i32 q[3]; for(int k=0;k<3;k++) q[k]=ri(f[k]*4096);
  for(int c=0;c<C;c++) x[c]=s16_(x[c]+((q[0]*w[c]+q[1]*w[C+c]+q[2]*w[2*C+c]+b[c])>>l->sh));
}
#ifndef TURN
static void turn(i16*x,const i16*cs){                            // positions as rotations of pairs; halves the scale, so it cannot overflow
  for(int h=0;h<H;h++,x+=HW) for(int j=0;j<HW;j+=2){ i32 a=x[j],b=x[j+1],c=cs[j],d=cs[j+1]; x[j]=(a*c-b*d+32768)>>16; x[j+1]=(a*d+b*c+32768)>>16; }
}
#endif
static void attention(struct tts*t,const block*l,i32 T){
  i32 T4=up(T,8),T32=up(T,32); i16*x=t->x,mx[H*HW+16],R[64]; i32 hi=254;
  for(i32 i=0;i<T;i+=B){ int m=T-i<B?T-i:B;                      // queries and keys as bytes, one unit per frame and head; values stay 16 bit
    for(int j=0;j<m;j++) lnorm(t,&l->n1,x+(i+j)*C,C,t->y+j*C);
    full(t,&l->qkv,t->y,C,m,t->z,3*C);
    for(int j=0;j<m;j++){ i16*z=t->z+j*3*C; turn(z,t->rc+(i+j)*HW); turn(z+C,t->rc+(i+j)*HW); memcpy(t->v+(i+j)*C,z+2*C,2*C);
      for(int h=0;h<H;h++){ t->uq[(i+j)*H+h]=row8(z+h*HW,HW,t->q8+((size_t)h*T+i+j)*HW); unit u=t->uk[(i+j)*H+h]=row8(z+C+h*HW,HW,t->k8+((size_t)h*T+i+j)*HW); i32 v=(i32)(u.f*127+.5f); hi=v>hi?v:hi; } } }
  float inv=rcp((float)hi); maxabs_cols_s16(t->v,C,T,C,mx);
  for(int h=0;h<H;h++){
    pack_k_u8(t->k8+(size_t)h*T*HW,HW,T,HW,t->pk); for(i32 i=0;i<T32;i++){ i32 v=i<T?(i32)(t->uk[i*H+h].f*127*inv*32768):0; t->mk[i]=v>32767?32767:v; }
    i32 lo=32767,vh=254,e,q; for(int c=0;c<HW;c++){ i32 v=mx[h*HW+c]<254?254:mx[h*HW+c]; lo=v<lo?v:lo; vh=v>vh?v:vh; }
    e=scale8(lo,&q); float iv=rcp((float)vh); i16 mv[64]={0}; memset(R,0,sizeof R);
    for(int c=0;c<HW;c++){ i32 v=mx[h*HW+c]<254?254:mx[h*HW+c]; R[c]=(127u<<(15+e))/v; i32 k=(i32)(v*iv*32768); mv[c]=k>32767?32767:k; }
    pack_v_u8(t->v+h*HW,C,T4,64,R,e,t->pv);                        // rows past the end meet probabilities of zero
    for(i32 i=0;i<T;i+=B){ int m=T-i<B?T-i:B; rowq r[B],r2[B]; const unit*u=t->uq+i*H+h; memset(t->sc,0,4*(size_t)m*T32);
      for(int j=0;j<m;j++) r[j]=row(l->fac*hi*(1/127.f)*u[j*H].f,u[j*H].sum);
      const i8*a=PACK(t->q8+((size_t)h*T+i)*HW,HW,m,HW,t->r8);
      for(i32 c=0;c<T32;c+=32){ MATMUL(a,HW,m,HW,t->pk+c*HW,t->acc,0); requant_add_s32(t->acc,m,r,t->mk+c,t->sc+c,T32); }
      for(int j=0;j<m;j++){ i32*s=t->sc+j*T32; for(i32 c=T;c<T32;c++) s[c]=-(1<<29);
        i32 k[2]; softmax_s32(s,T32,t->ex,t->p8+j*T32,t->p9+j*T32,k);
        float f=vh*(1/2032.f)*rcp(l->wide?k[0]+k[1]*(1/128.f):(float)k[0]); r[j]=row(f,k[0]); r2[j]=row(f*(1/128.f),k[1]); }                 // divided by their own sum: a true mean of the values
      a=PACK(t->p8,T32,m,T4,t->r8); for(int c=0;c<64;c+=32){ MATMUL(a,T32,m,T4,t->pv+c*T4,t->acc,0); requant_s32_s16(t->acc,m,r,mv+c,t->bz,t->av+i*(C+32)+h*HW+c,C+32); }
      if(l->wide) a=PACK(t->p9,T32,m,T4,t->r8);
      for(int c=0;l->wide&&c<64;c+=32){ i16*o=t->av+i*(C+32)+h*HW+c; MATMUL(a,T32,m,T4,t->pv+c*T4,t->acc,0); requant_s32_s16(t->acc,m,r2,mv+c,t->bz,t->two,32); for(int j=0;j<m;j++) add_s16(o+j*(C+32),t->two+j*32,32,o+j*(C+32)); } }
  }
  for(i32 i=0;i<T;i+=B){ int m=T-i<B?T-i:B; full(t,&l->out,t->av+i*(C+32),C+32,m,t->y,C); add_s16(x+i*C,t->y,m*C,x+i*C); }
}
static void feed(struct tts*t,const block*l,i32 T){              // convolution over 7 frames and the wide pair of products, B frames at a time
  i16*x=t->x,*y=t->y; const i16*w[9]; i32 have=0;                // y holds normalised frames i-3 .. i+B+2
  for(i32 i=0;i<T;i+=B){ int m=T-i<B?T-i:B; if(i){ memmove(y,y+B*C,6*2*C); }
    for(;have<T&&have<i+B+3;have++) lnorm(t,&l->n2,x+have*C,C,y+(have-i+3)*C);
    for(int j=0;j<m;j++){ for(int k=0;k<9;k++){ i32 a=i+j+k-4; w[k]=k==0||k==8||a<0||a>=T?t->zero:y+(a-i+3)*C; } dwconv_s16(w,AT(s16,l->dw.w),AT(s32,l->dw.b),C,l->dw.sh,t->z+j*C); }
    full(t,&l->ex,t->z,C,m,t->z,FF); swish_s16(t->z,m*FF,l->shl,t->sig,t->z); full(t,&l->pr,t->z,FF,m,t->z,C); add_s16(x+i*C,t->z,m*C,x+i*C); }
}
static void layer(struct tts*t,int i,i32 T){ attention(t,t->f->b+i,T); feed(t,t->f->b+i,T); }
static void conv3(struct tts*t,const fc*f,i32 shl,const norm*n,const i16*x,int d,i32 N,i16*y){                       // 3 tokens -> 128, GELU, norm
  _Alignas(128) i16 r[3*C],o[128]; for(i32 i=0;i<N;i++){ for(int k=0;k<3;k++) memcpy(r+k*d,i+k<1||i+k>N?t->zero:x+(i+k-1)*d,2*d); full(t,f,r,3*d,1,o,128); swish_s16(o,128,shl,t->sig,o); lnorm(t,n,o,128,y+i*128); }
}
static void durations(struct tts*t){                             // frames per token, then one row per frame
  const voice*f=t->f; i32 N=t->N; i16*a=t->v,*b=a+N*128,*x=t->x; float*p=t->p; t->T=0;
  for(i32 i=0;i<N;i++) lnorm(t,&f->nen,x+i*C,C,t->h+i*C);
  conv3(t,&f->dc1,f->ds1,&f->dn1,t->h,C,N,a); conv3(t,&f->dc2,f->ds2,&f->dn2,a,128,N,b);
  for(i32 i=0;i<N;i++){ _Alignas(128) i16 q[32]; full(t,&f->dout,b+i*128,128,1,q,32); int d=ri((fexp(lim(q[0]*f->sd,0,5.9939614f))-1)*rcp(t->speed)); d=d<1?1:d;
    if(!(t->ids[i]>=17||t->ids[i]==4)&&q[1]<=0) d=0;             // a pause that is not there
    if(t->T+d>t->maxt) d=t->maxt-t->T;
    t->dur[i]=d; t->T+=d; }
  const i16*v=AT(s16,f->fvoi)+t->voice*C;
  for(i32 i=0;i<N;i++){ i32 d=t->dur[i]; float per=rcp(d?d:1),ln=flog(1+d)*.25f; for(i32 j=0;j<d;j++,x+=C,p+=3){ float at=(j+.5f)*per,g[3]={at,1-at,ln}; add_s16(t->h+i*C,v,C,x); three(t,&f->pos,g,x); p[1]=t->ids[i]>=f->vowel; } }  // p[1]: vowel, until prosody()
}
static void prosody(struct tts*t){
  const voice*f=t->f; for(i32 i=0;i<t->T;i++){ _Alignas(128) i16 o[32]; float*p=t->p+3*i,v; i16*x=t->x+i*C; lnorm(t,&f->npr,x,C,x); full(t,&f->phead,x,C,1,o,32); v=o[1]*f->sp[1];
    if(p[1]>0&&v<2) v=2;                                         // a vowel is voiced by definition
    p[0]=o[0]*f->sp[0]; p[1]=v; p[2]=o[2]*f->sp[2]; float g[3]={lim(p[0],-2,1.5f),v>0,lim(p[2],-4.5f,3)}; three(t,&f->proj,g,x); }
}
int tts_step(struct tts*t){                                      // 1: more to do, 0: sound is ready
  int s=t->step++;
  if(s<4) layer(t,s,t->N);
  else if(s==4) durations(t);
  else if(s<7) layer(t,s-1,t->T);
  else if(s==7) prosody(t);
  else if(s<13) layer(t,s-2,t->T);
  else { if(s==13){ for(i32 i=0;i<t->T;i++) lnorm(t,&t->f->nac,t->x+i*C,C,t->x+i*C); memset(&t->s,0,sizeof t->s); t->s.T=t->T; t->s.seed=2463534242u; } t->step=14; return 0; }
  return 1;
}
static void heads(struct tts*t,i32 i,i16*h,i16*n){ unit u=row8(t->x+i*C,C,t->a); product(t,&t->f->harm,t->a,&u,1,h,128,0); product(t,&t->f->noise,t->a,&u,1,n,64,0); }
// ---------------------------------------------------------------- source-filter synthesis
static inline i32 cosq(const struct tts*t,u32 a){ i32 j=a>>22; return t->cs[j]+(i32)(((i64)(t->cs[j+1]-t->cs[j])*(a&0x3fffff))>>22); }  // Q30; a: one turn = 2^32
static inline i32 exp2q(const struct tts*t,i32 x,i32*sh){ i32 f=x&0xffff,j=f>>8; *sh=x>>16; return t->e2[j]+(((t->e2[j+1]-t->e2[j])*(f&255))>>8); } // 2^(x/65536) = result(Q29) * 2^sh
// Complex transform of 2^b points in place; half: result divided by the number of points; dir: sign of the exponent.
static void fft(const struct tts*t,i32 (*z)[2],int b,int dir,int half){
  i32 n=1<<b; for(i32 i=1,j=0;i<n;i++){ i32 m=n>>1; for(;j&m;m>>=1) j^=m; j^=m; if(i<j) for(int k=0;k<2;k++){ i32 a=z[i][k]; z[i][k]=z[j][k]; z[j][k]=a; } }
  for(i32 m=1;m<n;m<<=1) for(i32 k=0;k<m;k++){ i32 a=k*(512/m),c=t->cs[a],s=dir*t->cs[(a+768)&1023];
    for(i32 i=k;i<n;i+=2*m){ i32*p=z[i],*q=z[i+m],r=(i32)(((i64)q[0]*c-(i64)q[1]*s+(1<<29))>>30),w=(i32)(((i64)q[1]*c+(i64)q[0]*s+(1<<29))>>30),x=p[0],y=p[1];
      if(half){ x>>=1; y>>=1; r>>=1; w>>=1; } q[0]=x-r; q[1]=y-w; p[0]=x+r; p[1]=y+w; } }
}
static i32 gauss(struct synth*z){ i32 s=0; for(int k=0;k<4;k++){ u32 x=z->seed; x^=x<<13; x^=x>>17; x^=x<<5; z->seed=x; s+=(i16)(x>>16)+(i16)x; }
  return (i32)(((i64)s*10274079)>>15); }                         // 8 uniform numbers together: unit power in Q24
static void sources(struct tts*t,i32 u){                         // 256 samples of pulses at the pitch and of two noises
  struct synth*z=&t->s; i32 T=z->T,at=u*HOP&(RING-1);
  if(u>=T){ memset(z->pul+at,0,4*HOP); memset(z->hf+at,0,4*HOP); memset(z->nz+at,0,4*HOP); return; }
  float f[2],v[2],n[2],g[2];
  for(int k=0;k<2;k++){ i32 i=u+k<T?u+k:T-1; const float*p=t->p; float l=p[3*i],a=p[3*(i?i-1:0)],b=p[3*(i+1<T?i+1:i)];
    if(t->f->lang){ float lo=a<l?a:l,hi=a<l?l:a,m=hi<b?hi:b; m=m>lo?m:lo; l=m+.035f*ftanh((l-m)*(1/.035f)); }   // single-frame pitch spikes: soft median of 3
    f[k]=lim(200*fexp(l+t->shift),50,600); v[k]=.45f*rcp(1+fexp(-p[3*i+1])); g[k]=rsqrt(1+.5f*v[k]*v[k]); n[k]=v[k]*g[k]; }
  float lr=(flog(f[1])-flog(f[0]))*(1.f/HOP),ra=fexp(lr),K=.47f*TTS_RATE*rcp(f[0]),am=rsqrt(K*.5f),rk=fexp(-lr),rs=fexp(lr*.5f),inc=f[0]*(4294967296.f/TTS_RATE);
  for(i32 i=0;i<HOP;i++){                                        // closed form of a sum of K equal harmonics; the top one fades in and out
    z->ph+=(u32)(i32)inc; u32 a=z->ph; i32 w=(i32)K; float d=2*(float)cosq(t,(a>>1)-0x40000000u),s;       // sin x = cos(x - quarter turn)
    s=d<200?w:cosq(t,(u32)(((uint64_t)(2*w+1)*a)>>1)-0x40000000u)*(d<0?-rcp(-d):rcp(d))-.5f;
    z->pul[at+i]=(i32)((s+(K-w)*(cosq(t,(u32)(w+1)*a)/1073741824.f))*am*16777216.f); z->nz[at+i]=gauss(z);
    if(t->f->lang){ float m=i*(1.f/HOP); z->hf[at+i]=(i32)(gauss(z)*(g[0]+(g[1]-g[0])*m+(n[0]+(n[1]-n[0])*m)*(cosq(t,a)/1073741824.f))); }
    inc*=ra; K*=rk; am*=rs; }
}
// Both filter shapes of frame i from one transform: harmonic cepstrum in the real part, noise cepstrum in the imaginary part.
static void shapes(struct tts*t,i32 i,struct env*e){
  _Alignas(128) i16 h[128],n[64]; i32 (*c)[2]=t->s.a; memset(c,0,sizeof t->s.a); heads(t,i,h,n);
  for(int k=0;k<80;k++) c[k][0]=h[k]*32768;                      // Q11 -> Q26; the transform divides by 512, so logs come out in Q17
  for(int k=0;k<16;k++) c[511-k][0]=h[80+k]*32768;
  for(int k=0;k<32;k++) c[k][1]=n[k]*32768;
  fft(t,c,9,-1,1);
  for(int k=0;k<=256;k++){ i32*a=c[k],*b=c[(512-k)&511]; e->re[k]=(a[0]+b[0])>>1; e->im[k]=(a[1]-b[1])>>1; if(!(k&1)){ e->nre[k/2]=(a[1]+b[1])>>1; e->nim[k/2]=(b[0]-a[0])>>1; } }
  float g[4],a=0,b=0; e->gh[0]=h[96]*t->f->sceh; e->gh[1]=h[97]*t->f->sceh; e->v=rcp(1+fexp(-t->p[3*i+1])); for(int k=0;k<4;k++) g[k]=n[32+k]*t->f->scen;
  if(t->f->lang){ float q=(g[0]-g[1]+g[2]-g[3])*.25f*e->v; for(int k=0;k<4;k++){ a+=fexp(2*g[k]); g[k]-=k&1?-q:q; b+=fexp(2*g[k]); } a=.5f*(flog(a)-flog(b)); for(int k=0;k<4;k++) g[k]+=a; } // no 187 Hz flutter in voiced sounds
  memcpy(e->gn,g,sizeof g);
}
struct part { const i32*re[2],*im[2]; float gain,v; i32 at; };   // one short block: filter (mean of two shapes), log gain, voicing, first sample
// Two blocks at once: window, transform, filter, transform back, window, add. hf: second source mixed in above the voice's harmonics.
static void filter(struct tts*t,const i32*src,const i32*hf,int b,const struct part p[2]){
  struct synth*z=&t->s; i32 n=1<<b,hs=512>>b; i32 (*a)[2]=z->a,(*d)[2]=z->d,(*m)[257]=z->m,y[2][2],top[2],A[2],B[2];   // m: magnitudes
  for(int k=0;k<n;k++) for(int j=0;j<2;j++){ i32 w=t->han[k*hs],at=(p[j].at+k)&(RING-1); a[k][j]=(i32)(((i64)src[at]*w)>>30); if(hf) d[k][j]=(i32)(((i64)hf[at]*w)>>30); }
  fft(t,a,b,-1,1); if(hf) fft(t,d,b,-1,1);
  for(int j=0;j<2;j++){ i32 g=(i32)(p[j].gain*131072),hi=-14*131072; const struct part*q=p+j; uint64_t lo=1,up=1;
    for(int k=0;k<=n/2;k++){ i32 l=((q->re[0][k]+q->re[1][k])>>1)+g; l=l>6*131072?6*131072:l<-14*131072?-14*131072:l; m[j][k]=l; hi=l>hi?l:hi; }
    for(int k=0;k<=n/2;k++){ i32 s,e=exp2q(t,m31(m[j][k]-hi,1549082005),&s); m[j][k]=s<-30?0:e>>-s; }
    top[j]=hi; if(!hf) continue;
    for(int k=2;k<=17;k++) lo+=(uint64_t)(m[j][k]>>8)*(m[j][k]>>8);
    for(int k=75;k<=223;k++) up+=(uint64_t)(m[j][k]>>8)*(m[j][k]>>8);
    float s=lim((flog((float)up)-flog((float)lo))*.434294482f+2.8f-.969101f,0,1);  // 10 lg((up/149)/(lo/16)) from -28 to -18 dB
    A[j]=(i32)((1-s)*32768); B[j]=(i32)(s*q->v*32768); }
  for(int k=0;k<=n/2;k++){ int r=(n-k)&(n-1);
    for(int j=0;j<2;j++){                                        // the two real signals of one complex transform
      i32 x0=j?(a[k][1]+a[r][1])>>1:(a[k][0]+a[r][0])>>1,x1=j?(a[r][0]-a[k][0])>>1:(a[k][1]-a[r][1])>>1;
      if(hf){ i32 h0=j?(d[k][1]+d[r][1])>>1:(d[k][0]+d[r][0])>>1,h1=j?(d[r][0]-d[k][0])>>1:(d[k][1]-d[r][1])>>1;
        i32 l=(A[j]*t->cv[k]+B[j]*t->ch[k])>>15,o; l=l>32767?32767:l; o=32767-l;
        l=t->sq[l>>5]+(((t->sq[(l>>5)+1]-t->sq[l>>5])*(l&31))>>5); o=t->sq[o>>5]+(((t->sq[(o>>5)+1]-t->sq[o>>5])*(o&31))>>5); x0=rnd(x0,l)+rnd(h0,o); x1=rnd(x1,l)+rnd(h1,o); }
      u32 f=(u32)(((i64)((p[j].im[0][k]+p[j].im[1][k])>>1)*341782638)>>16); i64 c=((i64)cosq(t,f)*m[j][k])>>29,s=((i64)cosq(t,f-0x40000000u)*m[j][k])>>29;
      y[j][0]=(i32)((x0*c-x1*s)>>30); y[j][1]=k&&k<n/2?(i32)((x1*c+x0*s)>>30):0; }
    a[k][0]=y[0][0]-y[1][1]; a[k][1]=y[0][1]+y[1][0]; a[r][0]=y[0][0]+y[1][1]; a[r][1]=y[1][0]-y[0][1]; }
  fft(t,a,b,1,0);
  for(int j=0;j<2;j++){ if(p[j].at<=-n) continue; i32 s,e=exp2q(t,m31(top[j],1549082005),&s);
    for(int k=0;k<n;k++) z->out[(p[j].at+k)&(RING-1)]+=(i32)((((i64)a[k][j]*t->han[k*hs]>>30)*e)>>(27-s)); }   // Q26, window sum 3/2 taken out by the gain in tts_pull
}
int tts_pull(struct tts*t,int16_t*pcm,float gain){
  struct synth*z=&t->s; if(z->n>=z->T) return 0;
  for(;z->u<z->n+3;z->u++){ i32 u=z->u,T=z->T; struct env*b=z->e+(u&1),*a=z->e+(~u&1); sources(t,u);        // a: frame before, b: this frame
    if(u<T) shapes(t,u,b); else memcpy(b,a,sizeof *b); if(!u) memcpy(a,b,sizeof *a);
    int g=u<T,h=u<=T; if(!g){ b->gh[0]=b->gh[1]; for(int k=0;k<3;k++) b->gn[k]=b->gn[3]; } (void)h;            // past the end the last shape stays
    struct part q[2]={{{a->re,b->re},{a->im,b->im},a->gh[1],(a->v+b->v)/2,u*HOP-384},{{b->re,b->re},{b->im,b->im},b->gh[0],b->v,u*HOP-256}};
    filter(t,z->pul,t->f->lang?z->hf:0,9,q);
    struct part r[4]; for(int k=0;k<4;k++){ struct env*e=k?b:a; r[k]=(struct part){{e->nre,e->nre},{e->nim,e->nim},e->gn[(k+3)&3],0,u*HOP-192+64*k}; }
    filter(t,z->nz,0,8,r); filter(t,z->nz,0,8,r+2); }
  i32 at=z->n++*HOP&(RING-1),g=(i32)(gain*32768/1.5f); for(int i=0;i<HOP;i++) pcm[i]=s16_((i32)(((i64)z->out[at+i]*g+(1<<25))>>26)); memset(z->out+at,0,4*HOP);
  return HOP;
}
// ---------------------------------------------------------------- voice file, memory
static size_t place(struct tts*t,u8*m,i32 T){                    // the same list counts (m = 0) and hands out
  size_t o=up(sizeof *t,128),L=T>512?T:512;
#define TAKE(q,n) do{ if(m) t->q=(void*)(m+o); o+=((size_t)(n)*sizeof *t->q+127)/128*128; }while(0)
  TAKE(x,L*C); TAKE(h,TTS_TOKENS*C); TAKE(v,L*C+64>TTS_TOKENS*256?L*C+64:TTS_TOKENS*256); TAKE(rc,L*HW); TAKE(av,L*(C+32)+32); TAKE(z,B*FF); TAKE(y,(B+6)*C); TAKE(mk,L);
  TAKE(a,B*FF); TAKE(q8,L*C); TAKE(k8,L*C); TAKE(p8,B*L); TAKE(p9,B*L); TAKE(a2,B*FF); TAKE(r8,B*(L>FF?L:FF)+1152); TAKE(two,B*32); TAKE(u2,B); TAKE(pk,L*HW); TAKE(pv,L*64); TAKE(acc,B*32); TAKE(sc,B*L); TAKE(dur,TTS_TOKENS); TAKE(uq,L*H); TAKE(uk,L*H); TAKE(p,3*L);
  return o+256;                                                  // vector loads may look a little past an array
}
size_t tts_size(int T){ return place(0,0,up(T,32)); }
void tts_move(void*mem,const void*file){ struct tts*t=mem; place(t,mem,t->maxt); t->f=file; t->b=file; t->sig=AT(s16,t->f->phi); t->ex=AT(s16,t->f->ex); }
static const double inv2[]={1/2.,1/12.,1/30.,1/56.,1/90.,1/132.,1/182.,1/240.,1/306.,1/380.};   // 1/(k(k-1))
static i32 rd(double x){ return (i32)(x<0?x-.5:x+.5); }
static double cosine(double a){                                  // of a turns
  a-=(i32)a; if(a<0) a=-a; if(a>.5) a=1-a; double s=1; if(a>.25){ a=.5-a; s=-1; } a*=6.283185307179586; a*=a; double r=1; for(int k=20;k>0;k-=2) r=1-r*a*inv2[k/2-1]; return s*r;
}
static i16 fade(double x){ return (i16)rd(16383.5*(1+cosine(x<=0?0:x>=1?.5:x/2))); }
struct tts*tts_open(const void*file,size_t len,void*mem,int T){
  const voice*f=file; if(len<sizeof *f||f->magic!=0x32535454||f->size!=len) return 0;
  struct tts*t=mem; memset(t,0,sizeof *t); T=up(T,32); t->maxt=T=T>512?T:512; tts_move(mem,file); t->step=14;
  for(int j=0,k;j<HW;j+=2){ double f=1; for(k=0;k<j;k+=2) f*=.68129206905796129; for(int i=0;i<T;i++){ double a=i*f*.15915494309189534; t->rc[i*HW+j]=rd(32767*cosine(a)); t->rc[i*HW+j+1]=rd(32767*cosine(a-.25)); } }
  double q=536870912; for(int i=0;i<=256;i++,q*=1.0027112750502025) t->e2[i]=rd(q);
  for(int i=0;i<=1024;i++){ t->cs[i]=rd(1073741824*cosine(i/1024.)); i32 v=i?t->sq[i-1]:0; while((i64)(2*v+1)*(2*v+1)*256<(i64)32767*32767*i) v++; t->sq[i]=v; }  // round(32767 sqrt(i/1024))
  t->sq[1025]=32767; for(int i=0;i<512;i++) t->han[i]=rd(536870912*(1-cosine(i/512.)));
  for(int i=0;i<=256;i++){ double h=i*46.875; t->cv[i]=fade((h-3500)/3000); t->ch[i]=fade((h-1600)/1600); }
  return t;
}
int tts_start(struct tts*t,const int16_t*ids,const uint8_t*st,int n,int voice,float speed,float shift){
  const struct voice*f=t->f; if(n<1||n>TTS_TOKENS||voice<0||voice>=f->nvoice) return 0;
  for(int i=0;i<n;i++) if(ids[i]<0||ids[i]>=f->nvoc||st[i]>2) return 0;
  t->N=n; t->voice=voice; t->speed=speed; t->shift=shift; t->step=0; t->T=0; memcpy(t->ids,ids,2*n);
  for(i32 i=0;i<n;i++){ i16*x=t->x+i*C; add_s16(AT(s16,f->tok)+ids[i]*C,AT(s16,f->str)+st[i]*C,C,x); add_s16(x,AT(s16,f->voi)+voice*C,C,x); }
  return 1;
}
int tts_frames(const struct tts*t){ return t->T; }
const int32_t*tts_durations(const struct tts*t){ return t->dur; }
void tts_heads(struct tts*t,int i,int16_t*h,int16_t*n,float*p){ heads(t,i,h,n); memcpy(p,t->p+3*i,12); }
// ---------------------------------------------------------------- the matrices large enough for the NPU: their places in the voice file
int tts_matrices(const void*file,u32*at){ const voice*f=file; const u8*b=file; int n=0; for(int i=0;i<11;i++){ const fc*m[4]={&f->b[i].qkv,&f->b[i].out,&f->b[i].ex,&f->b[i].pr}; for(int j=0;j<4;j++) at[n++]=(u32)((const u8*)m[j]-b); } return n; }
