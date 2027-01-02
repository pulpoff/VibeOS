#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""facts.py [ru|en] [FIRST STEP]: questions about the world, as Vibe asks them (facts-ru.txt, facts-en.txt: question|pattern|pattern ...; every STEP-th from FIRST
on).  Is the answer right, false, looked up in the web, or does it say that it does not know?  The Russian ones with even numbers, counted from 0, were used
to find the words of an earlier version; the English ones for nothing but this."""
import os, re, sys
import ask

here = os.path.dirname(os.path.abspath(__file__)); DONT = r"don.t (know|have)|do not know|cannot|can.t|not (sure|certain)|no information|unable|не (знаю|могу|уверен|располаг)|нет (информации|доступа)|не ?известн"
def count(lang, first, step):
    name = {'ru': 'Russian', 'en': 'English'}[lang]; n = {'right': 0, 'false': 0, 'looked up': 0, 'does not know': 0}
    for l in [l for l in open('%s/facts-%s.txt' % (here, lang), encoding='utf8') if l.strip()][first::step]:
        q, *want = l.rstrip('\n').split('|'); m, tools = ask.vibe('%s\n\n[Answer in %s.]' % (q, name)); m[0]['content'] = m[0]['content'].replace('Russian', name); said = ''; action = None
        for kind, x in ask.ask(m, 60, tools):
            if kind == 'text': said += x
            else: action = x['name']
        what = 'looked up' if action == 'web_search' else 'right' if any(re.search(w, said.lower()) for w in want) else 'does not know' if re.search(DONT, said.lower()) else 'false'
        n[what] += 1
        if what == 'false': print('  false: %s | %s' % (q, (action or said)[:100].replace('\n', ' ')), flush=True)
    print('%s: %s' % (name, ', '.join('%d %s' % (v, k) for k, v in n.items())))

if __name__ == '__main__':
    a = sys.argv[1:]; langs = [a.pop(0)] if a and a[0] in ('ru', 'en') else ['en', 'ru']; first, step = map(int, a[:2]) if len(a) > 1 else (0, 1)
    for lang in langs: count(lang, first, step)
