#!/usr/bin/env python3
"""lpac stdio APDU driver backed by a freeEUICC `shell` card.

lpac's stdio driver sends JSON lines like:
  {"func":"connect","param":null}
  {"func":"transmit","param":"<apdu hex>"}
and expects:
  {"type":"apdu","payload":{"ecode":0,"data":"<response hex>"}}

This wrapper spawns `freeeuicc --state <state> shell` and forwards APDUs to it.
Run lpac with LPAC_APDU=stdio and pipe its stdio to this wrapper, e.g.:
  lpac profile download -s ... -m ... < /dev/null | ...
or use a pty/pipe pair (see tests/test_download.py).
"""
import argparse
import json
import os
import queue
import socket
import subprocess
import sys
import threading


class EuiccShell:
    def __init__(self, binary, state):
        self.proc = subprocess.Popen([binary, '--state', state, 'shell'],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, text=True, bufsize=1)
        self.q = queue.Queue()
        threading.Thread(target=self._reader, args=(self.proc.stdout, self.q), daemon=True).start()
        threading.Thread(target=self._reader, args=(self.proc.stderr, queue.Queue()), daemon=True).start()
        self.atr = self.send('RESET')

    def _reader(self, stream, q):
        for line in stream:
            q.put(line.rstrip('\n'))

    def send(self, cmd, timeout=10.0):
        self.proc.stdin.write(cmd + '\n')
        self.proc.stdin.flush()
        try:
            return self.q.get(timeout=timeout)
        except queue.Empty:
            return None


class BridgeCard:
    """APDUs through the running bridge's control socket (the modem's card)."""
    def __init__(self, path, timeout=60.0):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(timeout)
        self.sock.connect(path)
        self.file = self.sock.makefile('rwb', buffering=0)
        self.atr = self.send('RESET')

    def send(self, cmd, timeout=60.0):
        self.sock.settimeout(timeout)
        try:
            self.file.write((cmd + '\n').encode())
            line = self.file.readline()
            return line.decode().strip() if line else None
        except Exception:
            return None

    def close(self):
        try:
            self.send('QUIT', timeout=2.0)
        except Exception:
            pass
        try:
            self.file.close()
        except Exception:
            pass
        try:
            self.sock.close()
        except Exception:
            pass


def reply(ecode, data=None):
    payload = {'ecode': ecode}
    if data is not None:
        payload['data'] = data
    print(json.dumps({'type': 'apdu', 'payload': payload}), flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--euicc', default='/tmp/freeEUICC/target/release/freeeuicc')
    ap.add_argument('--state', default='/tmp/euicc_state')
    args = ap.parse_args()
    sock = os.environ.get('VIBEOS_ESIM_CARD_SOCK')
    if sock:
        card = BridgeCard(sock)
    else:
        card = EuiccShell(args.euicc, args.state)
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except Exception:
            print('lpac:', line, file=sys.stderr, flush=True)
            continue
        payload = req.get('payload') if isinstance(req.get('payload'), dict) else {}
        func = req.get('func', payload.get('func'))
        param = req.get('param', payload.get('param'))
        if func is None:
            # lpac's own CLI output ({"type":"lpa",...}) shares stdout with the driver.
            print('lpac:', line, file=sys.stderr, flush=True)
            continue
        if func == 'connect':
            card.send('RESET')
            reply(0)
        elif func == 'disconnect':
            reply(0)
        elif func == 'logic_channel_open':
            aid = param or ''
            n = len(aid) // 2
            resp = card.send('00A40400%02X%s' % (n, aid))
            if resp is None:
                reply(-1)
            elif resp.startswith('61') or resp.startswith('90'):
                # 61xx means the FCI is available; the caller will GET RESPONSE.
                reply(0)
            else:
                reply(-1)
        elif func == 'logic_channel_close':
            reply(0)
        elif func == 'transmit':
            resp = card.send(param or '')
            if resp is None:
                reply(-1)
            else:
                reply(0, resp)
        else:
            reply(-1)
    card.close()


if __name__ == '__main__':
    main()
