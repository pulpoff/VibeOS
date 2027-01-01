#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""facts.py [FIRST STEP]: questions about the world in Russian, as Vibe asks them (facts-ru.txt: question|pattern|pattern ...; every STEP-th from FIRST on).
The even ones, counted from 0, were used to find the words of the detour through English (../server/prompt.c), the odd ones were not."""
import os, re, sys
import ask

here = os.path.dirname(os.path.abspath(__file__)); first, step = map(int, sys.argv[1:3]) if len(sys.argv) > 2 else (1, 2)
Q = [l.rstrip('\n').split('|') for l in open(here + '/facts-ru.txt', encoding='utf8') if l.strip()][first::step]; right = 0
for q, *want in Q:
    m, tools = ask.vibe(q + '\n\n[Answer in Russian.]'); g = ask.ask(m, 60, tools); said = ''; ok = False
    for kind, x in g:		# no longer than it takes to know: two sentences
        said += x if kind == 'text' else 'ACTION ' + x['name']
        ok = any(re.search(w, said.lower()) for w in want)
        if ok or len(re.findall('[а-яa-z]{3}[.!?] ', said)) >= 2: break
    g.close(); right += ok; print('ok   ' if ok else 'WRONG', q, '|', said[:100].replace('\n', ' '), flush=True)
print('%d of %d right' % (right, len(Q)))
