#!/usr/bin/env python3
# see.py picture.jpg question [words]: asks the server about a picture
import base64,json,sys,time,urllib.request
p=base64.b64encode(open(sys.argv[1],'rb').read()).decode(); t0=time.time(); first=None
import os
v=json.load(open("./vibe.json")) if os.environ.get("TOOLS") else None
d=json.dumps({"stream":True,**({"tools":v["tools"]} if v else {}),"max_tokens":int(sys.argv[3]) if len(sys.argv)>3 else 80,"messages":([{"role":"system","content":v["system"]}] if v else [])+[{"role":"user","content":[{"type":"image_url","image_url":{"url":"data:image/jpeg;base64,"+p}},{"type":"text","text":sys.argv[2]}]}]},ensure_ascii=False).encode()
for l in urllib.request.urlopen(urllib.request.Request('http://127.0.0.1:8000/v1/chat/completions',d),timeout=100):
    if l.startswith(b'data: {'):
        for x in json.loads(l[6:])['choices']:
            c=x['delta'].get('content') or ''.join((k['function'].get('name') or '')+(k['function'].get('arguments') or '') for k in x['delta'].get('tool_calls') or [])
            if c: first=first or time.time()-t0; print(c,end='',flush=True)
print('\n   (first word after %.1f s, done after %.1f s)'%(first or 0,time.time()-t0))
