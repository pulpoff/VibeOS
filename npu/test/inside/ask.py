#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""ask.py truth|orders|exam-en OUT: asks the running service, on the phone, and writes down what was said and where in the service's own file the inside behind it
stands.  Start the service with VIBEOS_NPU_INSIDE=OUT.inside; FILES as for ../ask.py."""
import http.client, json, os, socket, sys
here = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, os.path.dirname(here)); import ask
what, out = sys.argv[1:3]; inside = out + '.inside'

def at(): return os.path.getsize(inside) if os.path.exists(inside) else 0
def aside(q):		# the service's own silent detour: the question in English and its answer
    s = socket.socket(socket.AF_UNIX); s.connect(ask.API); c = http.client.HTTPConnection('phone'); c.sock = s
    c.request('POST', '/v1/chat/completions', json.dumps({'messages': [{'role': 'system', 'content': 'x'}, {'role': 'user', 'content': q}], 'max_tokens': 60, 'stream': True, 'aside': 1}, ensure_ascii=False).encode())
    return ''.join(x['delta'].get('content') or '' for l in c.getresponse() if l.startswith(b'data: {') for x in json.loads(l[6:]).get('choices', []))

with open(out, 'w', encoding='utf8') as o:
    def put(*x): o.write('\t'.join(str(y).replace('\n', ' ').replace('\t', ' ') for y in x) + '\n'); o.flush()
    if what == 'orders':
        d = json.load(open(here + '/orders.json', encoding='utf8'))
        for order, lang, k, q in sorted(d['items'], key=lambda x: (x[1], x[2])):
            m, tools = ask.vibe(q); m = m[:1] + [x for u, a in d['talk'][lang][k] for x in ({'role': 'user', 'content': u}, {'role': 'assistant', 'content': a})] + m[1:]
            p = at(); list(ask.ask(m, 1, tools)); put(order, lang, q, p)
    else:
        for l in open('%s/%s.tsv' % (here, what), encoding='utf8'): kind, lang, q, pattern = l.rstrip('\n').split('\t'); p = at(); put(kind, lang, q, pattern, p, aside(q))
