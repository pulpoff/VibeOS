#!/usr/bin/env python3
# veval.py: Vibe's test requests and plain questions against the server: which action, if any
import json,sys,time,urllib.request
b='./'; v=json.load(open(b+'vibe.json')); m=json.load(open(b+'eval.json')); Q=[(x['say'],x['want']+x['any'],x['allowed']) for x in m]+[(l.strip(),[],[]) for l in open(b+'plain.txt') if l.strip()]
step=int(sys.argv[1]) if len(sys.argv)>1 else 1; Q=Q[::step]; r=[0,0,0,0]; bad=[]; t0=time.time()
for q,want,al in Q:
    d=json.dumps({"stream":True,"max_tokens":int(__import__("os").environ.get("WORDS","26")),"tools":v['tools'],"messages":[{"role":"system","content":v['system']},{"role":"user","content":q}]},ensure_ascii=False).encode(); got=None
    for l in urllib.request.urlopen(urllib.request.Request('http://127.0.0.1:8000/v1/chat/completions',d),timeout=600):
        if l.startswith(b'data: {'):
            x=json.loads(l[6:])['choices']
            for k in (x and x[0]['delta'].get('tool_calls',[])) or []: got=got or k['function']['name']
    if want: r[0]+=got in want or got in al; r[1]+=1
    else: r[2]+=got is None or got in al; r[3]+=1
    if not ((got in want or got in al) if want else (got is None or got in al)): bad.append('%s -> %s'%(q[:44],got))
print('actions right %d of %d, plain questions left alone %d of %d, %.1f s each'%(*r,(time.time()-t0)/len(Q))); print('; '.join(bad))
