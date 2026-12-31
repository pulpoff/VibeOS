#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""rough.py PROGRAM_ROOT MODELS: the service when things go wrong.  PROGRAM_ROOT: where the package's files lie (DESTDIR/usr), MODELS: the converted models.
Starts services of its own on a socket of its own, on the phone with the chip; FILES (ask.py) for a request with tools."""
import array, http.client, json, os, shutil, signal, socket, subprocess, sys, tempfile, threading, time
root, models = sys.argv[1:3]; T = tempfile.mkdtemp(prefix='npu'); os.environ['XDG_RUNTIME_DIR'] = T
import ask

def start(models, cache):
    env = dict(os.environ, XDG_CACHE_HOME=cache, VIBEOS_NPU_MODELS=models, VIBEOS_NPU_PROGRAMS=root + '/lib/vibeos-npu/dsp',
               VIBEOS_NPU_CONVERTER=root + '/libexec/vibeos-npu-convert', VIBEOS_NPU_TABLES=root + '/share/vibeos-npu')
    p = subprocess.Popen([root + '/libexec/vibeos-npu'], env=env, stderr=open(T + '/log', 'a'), stdout=subprocess.DEVNULL)
    for _ in range(50):
        if os.path.exists(ask.API): break
        time.sleep(.05)
    return p
def stop(p): p.terminate(); p.wait(); os.path.exists(ask.API) and os.unlink(ask.API)
def get(path):
    s = socket.socket(socket.AF_UNIX); s.connect(ask.API); c = http.client.HTTPConnection('phone'); c.sock = s; c.request('GET', path)
    r = c.getresponse(); return r.status, r.read()
def state(path='/v1/models'): return {m['id']: m['state'] for m in json.loads(get(path)[1])['data']}
def say(q, words=30): return ''.join(x for k, x in ask.ask([{'role': 'user', 'content': q}], words) if k == 'text').strip()
def check(name, ok, more=''): print('%-52s %s %s' % (name, 'ok' if ok else 'WRONG', more), flush=True); bad.append(name) if not ok else None
bad = []

os.makedirs(T + '/ro/vibeos-npu'); os.chmod(T + '/ro/vibeos-npu', 0o500)
p = start(models, T + '/ro'); t = time.time(); m, tools = ask.vibe('Set a timer for ten minutes'); got = list(ask.ask(m, 40, tools))
check('nothing can be kept: it answers all the same', any(k == 'action' for k, x in got), '%.0f s' % (time.time() - t)); stop(p)

os.makedirs(T + '/c/vibeos-npu'); p = start(models, T + '/c'); say('Hello.')
out = []; W = [threading.Thread(target=lambda i=i: out.append(say('Say the number %d and nothing else.' % i))) for i in (11, 12, 13)]
[w.start() for w in W]; [w.join() for w in W]; check('three at once', sorted(x.strip('.') for x in out) == ['11', '12', '13'], out)
g = ask.ask([{'role': 'user', 'content': 'Count from 1 to 200.'}], 600); [next(g) for _ in range(3)]; g.close(); time.sleep(.1); t = time.time(); a = say('Say yes.')
check('hung up in the middle: the next one is not kept waiting', time.time() - t < 3 and a, '%.1f s' % (time.time() - t))
kids = subprocess.run(['pgrep', '-P', str(p.pid)], capture_output=True, text=True).stdout.split()
threading.Timer(1.0, lambda: os.kill(int(kids[0]), signal.SIGKILL)).start()
try: say('Count from 1 to 200.', 600); died = 'no word of it'
except SystemExit as e: died = str(e)
check('the chip gave up: said so', 'gave up' in died, died); check('and the next one is answered', say('Say yes.')); check('a path that is not there', get('/v1/nothing')[0] == 404)
s = socket.socket(socket.AF_UNIX); s.connect(ask.API); s.send(b'POST /v1/chat/completions HTTP/1.1\r\nContent-Length: 99999999\r\n\r\n'); check('far too much', b'413' in s.recv(100)); s.close()
s = socket.socket(socket.AF_UNIX); s.connect(ask.API); s.send(b'\x00\xff nonsense\r\n\r\n'); s.settimeout(3); check('nonsense', b'404' in s.recv(100)); s.close(); stop(p)

# speaking and hearing: "The capital of Australia is Canberra, not Sydney." in the voice's own symbols
SAY = {'voice': 'en', 'speaker': 0, 'speed': 1,
       'tokens': [1, 26, 43, 3, 21, 51, 17, 47, 41, 74, 3, 52, 24, 3, 55, 27, 19, 36, 59, 35, 64, 3, 47, 28, 3, 21, 51, 33, 18, 50, 36, 43, 5, 33, 53, 19, 3, 27, 47, 20, 33, 48, 6, 2],
       'stress': [0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0, 0, 0]}
def post(path, body, some=None):
    s = socket.socket(socket.AF_UNIX); s.connect(ask.API); c = http.client.HTTPConnection('phone'); c.sock = s; c.request('POST', '/v1/audio/' + path, body); r = c.getresponse()
    return r.status, r.read(some) if some else r.read()
def speak(**more): return post('speech', json.dumps(dict(SAY, **more)))
def hear(pcm): a, b = post('transcriptions', pcm); return a, json.loads(b).get('text')
def lower(pcm):		# 24 kHz -> 16 kHz
    x = array.array('h', pcm); return array.array('h', [x[i * 3 // 2] if i % 2 == 0 else (x[i * 3 // 2] + x[min(i * 3 // 2 + 1, len(x) - 1)]) // 2 for i in range(len(x) * 2 // 3)]).tobytes()
p = start(models, T + '/c'); a, sound = speak(); b, text = hear(lower(sound)); check('said and heard', a == b == 200 and 'capital of Australia' in text and 'Sydney' in text, text)
a, b = post('transcriptions?language=ru', lower(sound)); check('only the letters of Russian', a == 200 and not any('a' <= c <= 'z' for c in json.loads(b)['text'].lower()), b.decode().strip()); check('a language nobody knows', post('transcriptions?language=qqqqqqqqqqqq', lower(sound))[1] == post('transcriptions', lower(sound))[1])
check('no sound at all, one sample, half a one', [hear(x) for x in (b'', b'\0\0', b'\0')] == [(200, '')] * 3); check('silence is no words', hear(bytes(320000)) == (200, ''))
long = lower(sound) + bytes(16000); long = (long * 40)[:1920000]; t = time.time(); a, text = hear(long); check('a minute, cut where it is quiet', a == 200 and text.count('Sydney') > 13, '%d times, %.1f s' % (text.count('Sydney'), time.time() - t))
check('more than a minute: 413', post('transcriptions', long + b'\0\0')[0] == 413)
check('wrong tokens, stress missing, nothing', [speak(tokens=[9999] * 3, stress=[0] * 3)[0], speak(stress=[0])[0], speak(tokens=[], stress=[])[0]] == [400] * 3)
check('another speaker is not there', speak(speaker=7)[0] == 400); check('a voice that is not there: 503', speak(voice='xx')[0] == 503)
check('too long for one breath', [speak(tokens=[30] * 600, stress=[0] * 600)[0], speak(tokens=[20, 30] * 200, stress=[1] * 400, speed=.25)[0]] == [413] * 2)
for i in range(6): post('speech', json.dumps(dict(SAY, speed=.4)), 1000 * i + 1)
t = time.time(); check('hung up while it speaks: the next one hears', speak()[1] == sound, '%.1f s' % (time.time() - t))
m = [{'role': 'user', 'content': 'My cat is called Muffin. Say hello to her.'}]; m += [{'role': 'assistant', 'content': ''.join(x for k, x in ask.ask(m, 40) if k == 'text')}, {'role': 'user', 'content': 'What is she called?'}]
speak(); hear(lower(sound)); check('a conversation goes on behind it', 'Muffin' in ''.join(x for k, x in ask.ask(m, 40) if k == 'text')); stop(p)

os.makedirs(T + '/m/lfm3'); open(T + '/m/lfm3/LFM3-1.7B-QAD-Q4_0.gguf', 'wb').write(b'GGUF' + os.urandom(5000)); p = start(T + '/m', T + '/c')
for _ in range(40):
    if state()['lfm3'] == 'failed': break
    time.sleep(.1)
time.sleep(.5); a = state(); b = state('/v1/models?again'); check('a broken file: failed, and only asked to it tries again', a['lfm3'] == 'failed' and b['lfm3'] == 'preparing', (a, b))
s = socket.socket(socket.AF_UNIX); s.connect(ask.API); c = http.client.HTTPConnection('phone'); c.sock = s; c.request('POST', '/v1/chat/completions', '{"messages":[]}'); check('no model: 503', c.getresponse().status == 503)
stop(p); os.chmod(T + '/ro/vibeos-npu', 0o700); shutil.rmtree(T); print('all well' if not bad else '%d wrong' % len(bad)); sys.exit(bool(bad))
