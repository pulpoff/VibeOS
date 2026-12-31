#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""talk.py [picture.jpg]: a conversation as Vibe keeps it, every question with all that was said before; the service should read only what is new"""
import sys, time, ask
m, tools = ask.vibe(''); m = m[:1]; Q = ['Tell me one fact about the Moon.', 'And one about Mars?', 'Which of the two is larger?', 'Set a timer for five minutes.', 'Thanks! Who wrote Hamlet?']
if len(sys.argv) > 1:
    import base64
    url = 'data:image/jpeg;base64,' + base64.b64encode(open(sys.argv[1], 'rb').read()).decode()
    Q = [[{'type': 'image_url', 'image_url': {'url': url}}, {'type': 'text', 'text': 'What is this?'}], 'What colour is it?', 'Where does it live?']
for q in Q:
    m.append({'role': 'user', 'content': q}); t = time.time(); first = None; s = ''; calls = []
    for kind, x in ask.ask(m, 100, tools):
        first = first or time.time() - t
        if kind == 'text': s += x
        else: calls.append(x)
    print('%5.2f s, %5.2f s  %s' % (first or 0, time.time() - t, s.strip() or calls), flush=True)
    m.append({'role': 'assistant', 'content': s.strip() or None, **({'tool_calls': [{'id': 'c%d' % i, 'type': 'function', 'function': c} for i, c in enumerate(calls)]} if calls else {})})
    if calls: m.append({'role': 'tool', 'tool_call_id': 'c0', 'content': '{"done": true}'}); m.append({'role': 'assistant', 'content': 'Done.'})
