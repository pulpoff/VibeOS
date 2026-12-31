# SPDX-License-Identifier: GPL-3.0-or-later
# Text -> phoneme ids + stress for the tiny-voca voices (English and Russian), standard library only.
# Own small implementation; the two projects' word lists are read as plain data:
#   DATA/lexicon.tsv, DATA/function_words.txt (English), DATA/stress.txt.gz (Russian).
# Words out of the lists: English is spelled by simple letter rules, Russian gets the stress on a guessed
# vowel (mark it by hand with + before the vowel). Full front ends: dizione and tiny-voca-ru (Apache-2.0).
import gzip,os,re,sys
DATA=os.environ.get('TTS_DATA') or os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','out','data')
SPEC=['<pad>','<bos>','<eos>','<sp>','<unk>',',','.','?','!',';',':','"',"'",'(',')','—','…']
EN=SPEC+'p b t d k ɡ f v θ ð s z ʃ ʒ h m n ŋ l ɹ j w tʃ dʒ ɾ ʔ ə ɐ ɚ ᵻ ɪ i iː ɛ æ ʌ ɑː ɔ ɔː ʊ uː ɜː eɪ aɪ ɔɪ oʊ aʊ iə oː ɑːɹ ɔːɹ oːɹ ɪɹ ɛɹ ʊɹ aɪɚ aɪə əl n̩'.split()
RU=SPEC+'p pʲ b bʲ t tʲ d dʲ k kʲ ɡ ɡʲ f fʲ v vʲ s sʲ z zʲ ʂ ʐ ɕ x xʲ ts tɕ m mʲ n nʲ l lʲ r rʲ j a o e i u ɨ ɐ ə'.split()
EN_V=set(EN[EN.index('ə'):]); RU_V=set('a o e i u ɨ ɐ ə'.split())
PUN=set(',.?!;:"\'()—…')

# ---------- numbers ----------
E1='zero one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen seventeen eighteen nineteen'.split()
E10='_ _ twenty thirty forty fifty sixty seventy eighty ninety'.split()
def en_num(n):
    if n<20: return E1[n]
    if n<100: return E10[n//10]+(' '+E1[n%10] if n%10 else '')
    if n<1000: return E1[n//100]+' hundred'+(' '+en_num(n%100) if n%100 else '')
    if n<10**6: return en_num(n//1000)+' thousand'+(' '+en_num(n%1000) if n%1000 else '')
    return ' '.join(E1[int(c)] for c in str(n))
R1='ноль один два три четыре пять шесть семь восемь девять десять одиннадцать двенадцать тринадцать четырнадцать пятнадцать шестнадцать семнадцать восемнадцать девятнадцать'.split()
R10='_ _ двадцать тридцать сорок пятьдесят шестьдесят семьдесят восемьдесят девяносто'.split()
R100='_ сто двести триста четыреста пятьсот шестьсот семьсот восемьсот девятьсот'.split()
def ru_num(n):
    if n<20: return R1[n]
    if n<100: return R10[n//10]+(' '+R1[n%10] if n%10 else '')
    if n<1000: return R100[n//100]+(' '+ru_num(n%100) if n%100 else '')
    if n<10**6:
        k,r=divmod(n,1000); a=ru_num(k).split(); one,few=k%10==1 and k%100!=11,k%10 in(2,3,4) and k%100 not in(12,13,14)
        if one: a[-1]='одна'
        if a[-1]=='два': a[-1]='две'
        return ' '.join(a if k>1 else [])+(' ' if k>1 else '')+('тысяча' if one else 'тысячи' if few else 'тысяч')+(' '+ru_num(r) if r else '')
    return ' '.join(R1[int(c)] for c in str(n))
def numbers(t,f): return re.sub(r'\d+',lambda m:' '+f(int(m[0]))+' ',re.sub(r'(\d):(\d\d)\b',r'\1 \2',t))

# ---------- English ----------
class English:
    sym=EN; vowels=EN_V
    def __init__(s):
        s.lex={}; s.fun={}
        for l in open(f'{DATA}/lexicon.tsv',encoding='utf-8'):
            if '\t' in l: w,p=l.rstrip('\n').split('\t',1); s.lex[w]=p
        for l in open(f'{DATA}/function_words.txt',encoding='utf-8'):
            c=re.split(r'\s{2,}',l.strip())
            if len(c)>=3 and not l.startswith('#'): s.fun[c[0]]=(c[1],s.ph(c[2]),s.ph(c[3]) if len(c)>3 else None)
    @staticmethod
    def ph(t): return [(p.lstrip('ˈˌ'),1 if p[0]=='ˈ' else 2 if p[0]=='ˌ' else 0) for p in t.split()]
    def promote(s,p):
        m=[x for _,x in p]
        if 1 in m or not p: return p
        k=len(m)-1-m[::-1].index(2) if 2 in m else next((i for i,(q,_) in enumerate(p) if q in EN_V),0)
        return [(q,1 if i==k else x) for i,(q,x) in enumerate(p)]
    LET=dict(zip('abcdefghijklmnopqrstuvwxyz','eɪ|b iː|s iː|d iː|iː|ɛ f|dʒ iː|eɪ tʃ|aɪ|dʒ eɪ|k eɪ|ɛ l|ɛ m|ɛ n|oʊ|p iː|k j uː|ɑːɹ|ɛ s|t iː|j uː|v iː|d ʌ b əl j uː|ɛ k s|w aɪ|z iː'.split('|')))
    def word(s,w):
        if w in s.lex: return s.ph(s.lex[w])
        for e,p in(("'s",[('z',0)]),('s',[('z',0)]),('ed',[('d',0)]),('ing',[('ɪ',0),('ŋ',0)])):
            if w.endswith(e) and w[:-len(e)] in s.lex: return s.ph(s.lex[w[:-len(e)]])+p
        return s.promote([q for c in w for q in s.ph(s.LET.get(c,''))])       # unknown: letter names
    def clause(s,ws):
        u=[]
        for w in ws:
            k,p,f=s.fun.get(w,('c',None,None)); u.append([w,k,p if p else s.word(w),f])
        follow=False
        for i in range(len(u)-1,-1,-1):                                       # sentence stress, right to left
            w,k,p,f=u[i]; end=i==len(u)-1; up=lambda:f or s.promote(p); off=[(q,0) for q,_ in p]
            u[i][2]=p={'u':lambda:off,'uf':lambda:up() if end else off,'ur':lambda:off if follow else up(),'s':lambda:p if follow else up(),
              'si':lambda:up() if not follow else p if i==0 else off,'pf':lambda:up() if end else p}.get(k,lambda:p)()
            follow=follow or any(x==1 for _,x in p)
        for a,b in zip(u,u[1:]):                                              # "the"/"to" before a vowel, linking r, flap
            if not a[2] or not b[2] or b[2][0][0] not in EN_V: continue
            q,x=a[2][-1]
            if a[0]=='the': a[2]=a[2][:-1]+[('ɪ',x)]
            elif a[0]=='to' and q=='ə': a[2]=a[2][:-1]+[('ʊ',x)]
            elif b[0] in('and','or','if'): pass
            elif len(q)>1 and q[-1]=='ɹ': a[2]=a[2][:-1]+[({'ɪɹ':'ɪ','ɛɹ':'ɛ','ʊɹ':'ʊ'}.get(q,q[:-1]),x),('ɹ',0)]
            elif q in('ɚ','ɜː','aɪɚ'): a[2]=a[2]+[('ɹ',0)]
            elif q=='t' and a[0] in('it','at'): a[2]=a[2][:-1]+[('ɾ',0)]
        return [x[2] for x in u if x[2]]
    def pieces(s,t):
        t=numbers(t.lower().replace('’',"'"),en_num)
        return re.findall(r"[a-z]+(?:'[a-z]+)*|[,.?!;:\"()—…]",t)

# ---------- Russian ----------
class Russian:
    sym=RU; vowels=RU_V
    SOFT={h:h+'ʲ' for h in 'p b t d k ɡ f v s z x m n l r'.split()}
    LV='аеёиоуыэюя'; CV=dict(zip('аяоёуюэеыи','a a o o u u e e ɨ i'.split()))
    CC=dict(zip('бвгджзйклмнпрстфхцчшщ','b v ɡ d ʐ z j k l m n p r s t f x ts tɕ ʂ ɕ'.split()))
    VOICED={'p':'b','t':'d','k':'ɡ','f':'v','s':'z'}; VOICED.update({k+'ʲ':v+'ʲ' for k,v in list(VOICED.items())}); VOICED['ʂ']='ʐ'
    DEV={v:k for k,v in VOICED.items()}
    OBS=set(VOICED)|set(DEV)|{'ɕ','x','xʲ','ts','tɕ'}
    PROCL=set('а и но да или что чтобы как если то не ни бы б же ж ли ль в во к ко с со у о об обо от ото из изо до по под подо над на за при про для без безо через перед между'.split())
    ENCL=set('бы б же ж ли ль то ка либо нибудь таки'.split())
    WORDS={'что':'што','чтоб':'штоб','чтобы':'штобы','ничто':'ништо','конечно':'конешно','сегодня':'севодня','его':'ево','бог':'бох','интернет':'интэрнэт','компьютер':'компьютэр','тест':'тэст','кафе':'кафэ'}
    KEEP=set('много немного строго дорого долго убого'.split())
    CL=[(re.compile(a),b) for a,b in((r'ть?ся$','ца'),(r'вств','ств'),(r'стск','ск'),(r'стн','сн'),(r'здн','зн'),(r'стл','сл'),(r'лнц','нц'),(r'рдц','рц'),(r'[тд]ств','цтв'))]
    def __init__(s):
        s.d={}
        for l in gzip.open(f'{DATA}/stress.txt.gz','rt',encoding='utf-8'):
            l=l.strip(); s.d.setdefault(l.replace('+','').replace('ё','е'),l)
        s.guessed=[]
    def stress(s,w):
        if '+' in w or 'ё' in w or w in s.PROCL: return w
        r=s.d.get(w)
        if r: return r
        v=[i for i,c in enumerate(w) if c in s.LV]
        if not v: return w
        if len(v)>1: s.guessed.append(w)
        k=v[len(v)//2] if len(v)>1 else v[0]; return w[:k]+'+'+w[k:]
    def respell(s,w):
        p=w.replace('+',''); q=s.WORDS.get(p,p)
        for a,b in s.CL: q=a.sub(b,q)
        if q.endswith(('ого','его')) and p not in s.KEEP and len(q)>3: q=q[:-2]+'во'
        if q==p: return w
        n=sum(c in s.LV for c in w[:w.index('+')]) if '+' in w else -1; o='';k=0
        for c in q:
            if c in s.LV: o+='+' if k==n else ''; k+=1
            o+=c
        return o
    def segs(s,w,unit):
        L=[];st=set()
        for c in w:
            if c=='+': st.add(len(L))
            else: L.append(c)
        if not st: st={i for i,c in enumerate(L) if c=='ё'}
        o=[]                                                                  # phone, letter, context, stressed, last vowel, word start, unit, word end
        for i,c in enumerate(L):
            b=L[i-1] if i else ''; a=L[i+1] if i+1<len(L) else ''
            if c in s.CC:
                p=s.CC[c]; p=s.SOFT[p] if p in s.SOFT and a and a in 'еёиюяь' else p; o.append([p,c,'',False,False,False,unit,False])
            elif c in s.LV:
                q=s.CV[c]
                if b in s.CC:
                    if b in 'жшц': x='hard' if c=='э' else 'hush'; q='ɨ' if c=='и' else q
                    else: x='soft' if o[-1][0][-1]=='ʲ' or o[-1][0] in('tɕ','ɕ','j') else 'hard'
                elif c in 'яюеё' or (b and b in 'ьъ' and c in 'ио'): o.append(['j','','',False,False,False,unit,False]); x='soft'
                else: x=''
                o.append([q,c,x,i in st,False,False,unit,False])
        v=[e for e in o if e[0] in RU_V]
        if v: v[-1][4]=True
        if o: o[0][5]=True; o[-1][7]=True
        return o
    def clause(s,ws):
        groups=[];pend=[]                                                     # phonetic words: a stressed word with its clitics
        for w in ws:
            for j,part in enumerate(w.split('-')):
                x=s.stress(part); hit='+' in x or 'ё' in x
                if hit: groups.append(pend+[x]); pend=[]
                elif groups and not pend and (j or part in s.ENCL): groups[-1].append(x)
                else: pend.append(x)
        if pend: groups[-1].extend(pend) if groups else groups.append(pend)
        return [g for g in (s.group(g) for g in groups) if g]
    def group(s,g):
        S=[]
        for n,w in enumerate(g):
            q=s.segs(s.respell(w),n)
            if q and q[0][0] in RU_V and S and S[-1][0] not in RU_V and S[-1][0][-1]!='ʲ' and S[-1][0] not in('tɕ','ɕ','j'):
                q[0][2]='hard'; q[0][0]='ɨ' if q[0][0]=='i' else q[0][0]
            S+=q
        for a,b in zip(S,S[1:]):                                              # легко -> x
            if a[0] in('ɡ','ɡʲ') and b[0] in('k','kʲ','tɕ') and a[6]==b[6]: a[0]='x' if a[0]=='ɡ' else 'xʲ'
        state=0                                                               # voicing, right to left; 0 voiceless, 1 voiced, None open
        for e in reversed(S):
            if e[0] not in s.OBS: state=None; continue
            if state==0: e[0]=s.DEV.get(e[0],e[0])
            elif state==1: e[0]=s.VOICED.get(e[0],e[0])
            if e[1]!='в': state=1 if e[0] in s.DEV else 0
        for a,b in reversed(list(zip(S,S[1:]))):                              # softening before soft
            if a[0] in s.SOFT and (b[0]==s.SOFT[a[0]] or (a[6]==b[6] and ((a[0]=='n' and b[0] in('tɕ','ɕ')) or (a[0] in 'sz' and b[0] in('tʲ','dʲ','nʲ') and not a[5])))): a[0]=s.SOFT[a[0]]
        o=[]
        for e in S:                                                           # doubled and merged consonants
            p=o[-1][0] if o else None; q=e[0]
            if p and p not in RU_V and q not in RU_V and o[-1][6]==e[6]:
                if p==q: continue
                if (p in('s','sʲ','ʂ') and q in('tɕ','ɕ')) or (p in('s','sʲ') and q=='ʂ') or (p in('z','zʲ') and q=='ʐ') or (p in('t','tʲ','d','dʲ') and q in('ts','tɕ')):
                    o[-1][0]='ɕ' if q=='tɕ' and p in('s','sʲ','ʂ') else q; continue
            o.append(e)
        S=o; V=[i for i,e in enumerate(S) if e[0] in RU_V]; m=next((i for i in V if S[i][3]),None)
        if m is not None:                                                     # vowel reduction
            for k,i in enumerate(V):
                e=S[i]
                if e[3] or e[1]=='ё' or e[0] in('u','i','ɨ'): continue
                nx=S[i+1][0] if i+1<len(S) else ''; soft=nx[-1:]=='ʲ' or nx in('tɕ','ɕ','j')
                pos='post' if i>m else 'pre1' if k+1<len(V) and V[k+1]==m else 'pre'
                je=i+2<len(S) and nx=='j' and S[i+2][7] and S[i+2][1]=='е'
                if e[0]=='e' and pos=='post' and ((e[7] and e[2]=='hush') or (je and e[2] in('soft','hush'))): e[0]='ə'
                elif e[2]=='soft': e[0]='ə' if e[0]=='a' and pos=='post' and e[4] and not soft else 'i'
                elif e[0]=='e': e[0]='e' if e[2] in('','hard') else 'ɨ'
                else: e[0]='ɐ' if pos=='pre1' or (pos=='pre' and e[2]=='') else 'ə'
        return [(e[0],int(e[3])) for e in S]
    def pieces(s,t): return re.findall(r'[а-яё+]+(?:-[а-яё+]+)*|[,.?!;:"()—…]',numbers(t.lower(),ru_num))

def phonemize(f,text):
    P=f.pieces(text); sy=['<bos>'];st=[0];ws=[]; ids={x:i for i,x in enumerate(f.sym)}
    def flush():
        if ws:
            for w in f.clause(ws):
                if sy[-1] in ids and ids[sy[-1]]>=17: sy.append('<sp>');st.append(0)
                for p,x in w: sy.append(p);st.append(x)
            ws.clear()
    for i,p in enumerate(P):
        if p in PUN:
            flush()
            if p in '()—…': p=',' if any(q not in PUN for q in P[i+1:]) else '.'
            if p in '.!?' and any(q not in PUN for q in P[i+1:]): p=','       # one sentence per call; inner marks are pauses
            if len(sy)>1 and sy[-1] not in PUN: sy.append(p);st.append(0)
        else: ws.append(p)
    flush()
    if sy[-1] not in('.','!','?'): sy.append('.');st.append(0)                # without a final mark the last word breaks off
    sy.append('<eos>');st.append(0)
    return [ids[x] for x in sy],st,sy
def front(lang): return English() if lang=='en' else Russian()
if __name__=='__main__':
    lang,text=sys.argv[1],' '.join(sys.argv[2:]); f=front(lang); i,st,sy=phonemize(f,text)
    print(' '.join(('ˈ' if x==1 else 'ˌ' if x==2 else '')+p for p,x in zip(sy,st)),file=sys.stderr)
    if getattr(f,'guessed',None): print('stress guessed:',f.guessed,file=sys.stderr)
    print(' '.join(f'{a}:{b}' for a,b in zip(i,st)))
