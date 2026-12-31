#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Asks the running service, over its socket.
  ask.py say "question" ...            plain questions
  ask.py act "request" ...             as Vibe does: its own instructions and all its actions (FILES/vibe.json: {"system": ..., "tools": [...]})
  ask.py see picture.jpg "question"    about a picture
  ask.py score [every n-th]            Vibe's test requests (FILES/eval.json: [{"say", "want", "any", "allowed"}]) and plain.txt: is it the right action?
FILES is the directory of these files, by default the present one."""
import base64, http.client, json, os, socket, sys, time

FILES = os.environ.get('FILES', '.')
API = os.path.join(os.environ.get('XDG_RUNTIME_DIR', '/tmp'), 'vibeos-npu/api')

def ask(messages, words=200, tools=None):
    """yields ('text', s) and ('action', {...}) as they come"""
    s = socket.socket(socket.AF_UNIX); s.connect(API)
    c = http.client.HTTPConnection('phone'); c.sock = s
    b = {'messages': messages, 'max_tokens': words, 'stream': True, **({'tools': tools} if tools else {})}
    c.request('POST', '/v1/chat/completions', json.dumps(b, ensure_ascii=False).encode())
    for l in c.getresponse():
        if not l.startswith(b'data: {'): continue
        d = json.loads(l[6:])
        if 'error' in d: raise SystemExit(d['error']['message'])
        for x in d['choices']:
            if x['delta'].get('content'): yield 'text', x['delta']['content']
            for k in x['delta'].get('tool_calls', []): yield 'action', k['function']

def show(messages, words=200, tools=None):
    t = time.time(); first = None
    for kind, x in ask(messages, words, tools):
        first = first or time.time() - t
        print(x if kind == 'text' else 'ACTION %s %s' % (x['name'], x['arguments']), end='', flush=True)
    print('\n   (first word after %.2f s, done after %.2f s)' % (first or 0, time.time() - t), flush=True)

def vibe(q):
    v = json.load(open(FILES + '/vibe.json'))
    return [{'role': 'system', 'content': v['system']}, {'role': 'user', 'content': q}], v['tools']

def score(step):
    here = os.path.dirname(os.path.abspath(__file__)); t = time.time()
    Q = [(x['say'], x['want'] + x['any'], x['allowed']) for x in json.load(open(FILES + '/eval.json'))]
    Q = (Q + [(l.strip(), [], []) for l in open(here + '/plain.txt') if l.strip()])[::step]
    right = {True: [0, 0], False: [0, 0]}; bad = []
    for q, want, allowed in Q:
        m, tools = vibe(q); got = next((x['name'] for k, x in ask(m, 26, tools) if k == 'action'), None)
        ok = got in allowed or (got in want if want else got is None)
        right[bool(want)][0] += ok; right[bool(want)][1] += 1
        if not ok: bad.append('%s -> %s' % (q[:44], got))
    print('actions right %d of %d, plain questions left alone %d of %d, %.1f s each' % (*right[True], *right[False], (time.time() - t) / len(Q)))
    print('; '.join(bad))

if __name__ == '__main__':
    what, *a = sys.argv[1:] or ['']
    if what == 'say':
        for q in a: print('>', q); show([{'role': 'user', 'content': q}])
    elif what == 'act':
        for q in a: print('>', q); m, tools = vibe(q); show(m, 200, tools)
    elif what == 'see' and len(a) == 2:
        p = 'data:image/jpeg;base64,' + base64.b64encode(open(a[0], 'rb').read()).decode()
        show([{'role': 'user', 'content': [{'type': 'image_url', 'image_url': {'url': p}}, {'type': 'text', 'text': a[1]}]}])
    elif what == 'score': score(int(a[0]) if a else 1)
    else: sys.exit(__doc__)
