#!/usr/bin/env python3
# vibe.py "question" ...: asks as Vibe does: its own system prompt and all its actions
import json,sys,time,urllib.request
v=json.load(open('./vibe.json'))
for q in sys.argv[1:]:
    b=json.dumps({"model":"lfm3-1.7b","stream":True,"max_tokens":200,"tools":v['tools'],"messages":[{"role":"system","content":v['system']},{"role":"user","content":q}]},ensure_ascii=False).encode(); t=time.time(); first=0; s=''; c=[]
    for l in urllib.request.urlopen(urllib.request.Request('http://127.0.0.1:8000/v1/chat/completions',b,{'Content-Type':'application/json'}),timeout=600):
        if l.startswith(b'data: {'):
            x=json.loads(l[6:])['choices']
            if x: d=x[0]['delta']; first=first or time.time()-t; s+=d.get('content') or ''; c+=d.get('tool_calls',[])
    print('>',q,'\n ',' '.join(s.split())[:300],*['ACTION %s %s'%(k['function']['name'],k['function']['arguments']) for k in c],'\n   [first %.1f s, all %.1f s]'%(first,time.time()-t),flush=True)
