#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""later.py [FIRST STEP]: orders that come after other questions; asked alone they say nothing about that (ask.py score).
Vibe's test requests (FILES/eval.json) and plain.txt, every STEP-th from FIRST on, each behind two or three questions and answers in its language; then
orders that lean on what was said before, with the results of actions as Vibe passes them on."""
import json, os, sys
import ask

TALK = {'en': [('Who painted the Mona Lisa?', 'Leonardo da Vinci painted it, around 1503.'), ('How far away is the Moon?', 'About 384,000 kilometres on average.'), ('Thanks!', "You're welcome.")],
        'de': [('Wer war Goethe?', 'Ein deutscher Dichter, er schrieb den Faust.'), ('Warum ist das Meer salzig?', 'Flüsse spülen Salze aus dem Gestein ins Meer.')],
        'ru': [('Что такое фотосинтез?', 'Так растения получают пищу из света, воды и углекислого газа.'), ('Кто такой Моцарт?', 'Австрийский композитор восемнадцатого века.'), ('Спасибо!', 'Пожалуйста.')]}
GERMAN = ' ich der die das mir was wann ist mach stell wie meine meinem mein '

def user(s): return {'role': 'user', 'content': s}
def said(s): return {'role': 'assistant', 'content': s}
def did(name, args, result):
    return [{'role': 'assistant', 'content': None, 'tool_calls': [{'id': name, 'type': 'function', 'function': {'name': name, 'arguments': json.dumps(args)}}]},
            {'role': 'tool', 'tool_call_id': name, 'content': json.dumps(result, ensure_ascii=False)}]
def language(q):
    w = q.lower()
    if any('а' <= c <= 'я' for c in w): return 'ru'
    return 'de' if set(w) & set('äöüß') or any(' %s ' % x in GERMAN for x in w.strip('.?!').split()) else 'en'

def requests(first, step):
    Q = [(x['say'], x['want'] + x['any'], x['allowed']) for x in json.load(open(ask.FILES + '/eval.json'))]
    Q += [(l.strip(), [], []) for l in open(os.path.dirname(os.path.abspath(__file__)) + '/plain.txt') if l.strip()]
    right = {True: [0, 0], False: [0, 0]}
    for q, want, allowed in Q[first::step]:
        m, tools = ask.vibe(q); before = [x for u, a in TALK[language(q)] for x in (user(u), said(a))]
        g = ask.ask(m[:1] + before + m[1:], 26, tools); kind, x = next(g, ('text', '')); g.close()
        got = x['name'] if kind == 'action' else None; ok = got in allowed or (got in want if want else got is None)
        right[bool(want)][0] += ok; right[bool(want)][1] += 1
        if not ok: print('   %s -> %s' % (q, got), flush=True)
    print('actions right %d of %d, plain questions left alone %d of %d' % (*right[True], *right[False]))

def leaning():
    call = [user('Кто звонил последним?'), *did('get_recent_calls', {'limit': 1}, {'calls': [{'name': 'Том Бергер', 'type': 'missed', 'time': '14:20'}]}), said('Последним звонил Том Бергер в 14:20.')]
    timer = [user('Поставь таймер на десять минут'), *did('set_timer', {'minutes': 10}, {'ok': True}), said('Таймер на десять минут поставлен.')]
    capital = [user('Столица Кении?'), said('Столица Кении — Найроби.')]; right = 0
    cases = [(call, 'Перезвони ему', 'propose_call', 'Том'), (call, 'Напиши ему, что я занят', 'propose_message', 'Том'), (timer, 'А теперь ещё один на пять минут', 'set_timer', '5'),
             (call + capital, 'Перезвони ему', 'propose_call', 'Том'), (timer + capital, 'Поставь ещё один, на три минуты', 'set_timer', '3')]
    m, tools = ask.vibe('')
    for before, q, name, word in cases:
        got = ''.join(x if k == 'text' else 'ACTION %(name)s %(arguments)s' % x for k, x in ask.ask(m[:1] + before + [user(q + '\n\n[Answer in Russian.]')], 60, tools))
        ok = 'ACTION ' + name in got and word in got; right += ok; print('%s %s | %s' % ('ok   ' if ok else 'WRONG', q, got[:100].replace('\n', ' ')), flush=True)
    print('%d of %d orders that lean on something' % (right, len(cases)))

if __name__ == '__main__':
    if len(sys.argv) > 2: requests(int(sys.argv[1]), int(sys.argv[2]))
    else: requests(0, 1); leaning()
    if sys.argv[1:2] == ['0']: leaning()
