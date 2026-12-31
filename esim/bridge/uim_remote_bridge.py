#!/usr/bin/env python3
"""QMI UIM Remote bridge: the POCO modem's remote SIM (UIMRMT, service 0x32) to a software eUICC.

The modem (Qualcomm SM7150, POCO X3 NFC / surya) exposes QMI UIM Remote over QRTR.  When the
AP offers a card on slot 2, the modem stops using its physical slot and sends every SIM/eUICC
APDU to us.  We forward the APDUs to a software eUICC and return the responses.  The modem's
NAS/RF stack then authenticates to the real operator with the USIM/ISIM inside the software
eUICC -- no eUICC hardware is needed.

Wire facts (verified on the POCO, 2026-12-31):
  QRTR: AF_QIPCRTR (42), SOCK_DGRAM, send to (node 0, port of UIMRMT service; 44 on surya).
  QMI service header: flags u8 (0 request, 2 response, 4 indication), txid u16, msg u16,
  tlv_len u16, then TLVs (type u8, length u16, value).
  UIMRMT messages:
    0x20 RESET
    0x21 EVENT:  TLV 0x01 {event u32, slot u32}, TLV 0x10 ATR {u8 len, bytes}
    0x22 APDU:   request TLVs 0x01 status u16, 0x02 slot u32, 0x03 apdu_id u32,
                 0x10 info {total u32, offset u32}, 0x11 response {u16 len, bytes}
    0x22 APDU_IND: 0x01 slot u32, 0x02 apdu_id u32, 0x03 command {u16 len, bytes}
    0x23 CONNECT_IND: 0x01 slot u32
    0x24 DISCONNECT_IND: 0x01 slot u32
    0x25 CARD_POWER_UP_IND: 0x01 slot u32, 0x10 timeout u32, 0x11 voltage u32
    0x26 CARD_POWER_DOWN_IND: 0x01 slot u32, 0x10 mode u32
    0x27 CARD_RESET_IND: 0x01 slot u32
  Events: 0 connection unavailable, 1 connection available, 2 card inserted, 3 card removed,
          4 card error, 5 card reset, 6 card wakeup.

The software eUICC is the freeEUICC card (cyyself/freeEUICC, built for aarch64 on the phone),
driven through its `shell` command: one command or APDU hex per line, one hex response per line.
"""

import argparse
import os
import queue
import re
import signal
import socket
import struct
import subprocess
import sys
import threading
import time

AF_QIPCRTR = 42
UIMRMT_SERVICE = 0x32

MSG_RESET = 0x20
MSG_EVENT = 0x21
MSG_APDU = 0x22
MSG_CONNECT_IND = 0x23
MSG_DISCONNECT_IND = 0x24
MSG_CARD_POWER_UP_IND = 0x25
MSG_CARD_POWER_DOWN_IND = 0x26
MSG_CARD_RESET_IND = 0x27

EV_CONN_UNAVAILABLE = 0
EV_CONN_AVAILABLE = 1
EV_CARD_INSERTED = 2
EV_CARD_REMOVED = 3
EV_CARD_ERROR = 4
EV_CARD_RESET = 5
EV_CARD_WAKEUP = 6

SEG_MAX = 1024


def find_uimrmt_port():
    """UIMRMT's QRTR port changes across modem boots; ask qrtr-lookup."""
    try:
        out = subprocess.check_output(['qrtr-lookup'], text=True, timeout=3)
    except Exception:
        return None
    for line in out.splitlines():
        if 'UIMRMT' in line:
            parts = line.split()
            # Service Version Instance Node Port
            if len(parts) >= 6:
                return int(parts[4])
    return None


def tlv(t, v):
    return struct.pack('<BH', t, len(v)) + v


def parse_tlvs(data):
    out = []
    i = 0
    while i + 3 <= len(data):
        t, l = struct.unpack_from('<BH', data, i)
        i += 3
        if i + l > len(data):
            break
        out.append((t, data[i:i + l]))
        i += l
    return out


class QmiUimRemote:
    def __init__(self, port=44, node=0):
        self.node = node
        self.port = port
        self.sock = socket.socket(AF_QIPCRTR, socket.SOCK_DGRAM)
        self.txid = 0

    def close(self):
        self.sock.close()

    def request(self, msg, tlvs=b'', timeout=5.0):
        self.txid = (self.txid + 1) & 0xffff
        txid = self.txid
        pkt = struct.pack('<BHHH', 0, txid, msg, len(tlvs)) + tlvs
        self.sock.sendto(pkt, (self.node, self.port))
        old_timeout = self.sock.gettimeout()
        end = time.time() + timeout
        try:
            while time.time() < end:
                self.sock.settimeout(max(0.01, end - time.time()))
                try:
                    data, _ = self.sock.recvfrom(4096)
                except socket.timeout:
                    break
                if len(data) < 7:
                    continue
                flags, rtx, rmsg, rtl = struct.unpack_from('<BHHH', data, 0)
                if flags == 2 and rtx == txid and rmsg == msg:
                    return parse_tlvs(data[7:7 + rtl])
        finally:
            self.sock.settimeout(old_timeout)
        raise TimeoutError('no response for message 0x%02x' % msg)

    def event(self, event, slot, atr=None):
        tlvs = tlv(0x01, struct.pack('<II', event, slot))
        if atr is not None:
            tlvs += tlv(0x10, bytes([len(atr)]) + atr)
        return self.request(MSG_EVENT, tlvs)

    def reset(self):
        return self.request(MSG_RESET)

    def apdu_response(self, slot, apdu_id, resp, status=0):
        base = tlv(0x01, struct.pack('<H', status))
        base += tlv(0x02, struct.pack('<I', slot))
        base += tlv(0x03, struct.pack('<I', apdu_id))
        total = len(resp)
        off = 0
        first = True
        while first or off < total:
            first = False
            chunk = resp[off:off + SEG_MAX]
            seg = base + tlv(0x10, struct.pack('<II', total, off))
            seg += tlv(0x11, struct.pack('<H', len(chunk)) + chunk)
            self.request(MSG_APDU, seg)
            off += len(chunk)
            if not total:
                break


class EuiccShell:
    """freeEUICC `shell`: one command or APDU hex per line, one hex response per line."""
    def __init__(self, binary, state):
        self.proc = subprocess.Popen([binary, '-v', '--state', state, 'shell'],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, text=True, bufsize=1)
        self.q = queue.Queue()
        self.err = queue.Queue()
        threading.Thread(target=self._reader, args=(self.proc.stdout, self.q), daemon=True).start()
        threading.Thread(target=self._reader, args=(self.proc.stderr, self.err), daemon=True).start()
        self.atr = None
        self.eid = None
        self.reset()

    def _reader(self, stream, q):
        for line in stream:
            q.put(line.rstrip('\n'))

    def send(self, cmd, timeout=5.0):
        self.proc.stdin.write(cmd + '\n')
        self.proc.stdin.flush()
        try:
            return self.q.get(timeout=timeout)
        except queue.Empty:
            return None

    def reset(self):
        self.atr = bytes.fromhex(self.send('RESET'))
        self.eid = self.send('EID')
        return self.atr

    def status(self, timeout=1.0):
        """Ask the card to log its status (freeEUICC's STATUS command, with -v)."""
        while not self.err.empty():
            self.err.get_nowait()
        self.send('STATUS')
        time.sleep(0.15)
        lines = []
        while not self.err.empty():
            lines.append(self.err.get_nowait())
        return lines

    def apdu(self, data):
        return self.send(data.hex())

    def close(self):
        self.proc.stdin.close()
        self.proc.terminate()
        self.proc.wait(timeout=2)


def control_server(sock_path, euicc, card_cond, card_busy, server_stop):
    """A local Unix socket for lpac: APDUs go to the same card the modem uses.

    While a client is connected the modem's APDUs are paused, so lpac's
    ES10b sequence is not interleaved with the modem's USIM reads.
    """
    try:
        os.unlink(sock_path)
    except OSError:
        pass
    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    srv.bind(sock_path)
    srv.listen(1)
    srv.settimeout(0.5)
    try:
        while not server_stop.is_set():
            try:
                conn, _ = srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with card_cond:
                card_busy[0] = True
                card_cond.notify_all()
            try:
                f = conn.makefile('rwb', buffering=0)
                for raw in f:
                    line = raw.decode().strip()
                    if not line:
                        continue
                    if line == 'QUIT':
                        break
                    try:
                        if line == 'RESET':
                            ans = euicc.reset().hex()
                        elif line == 'EID':
                            ans = euicc.eid
                        elif line == 'STATUS':
                            ans = '\n'.join(euicc.status())
                        else:
                            ans = euicc.apdu(bytes.fromhex(line))
                            if ans is None:
                                ans = 'ERR no response'
                    except Exception as e:
                        ans = 'ERR ' + str(e)
                    f.write((ans + '\n').encode())
                f.close()
            finally:
                conn.close()
                with card_cond:
                    card_busy[0] = False
                    card_cond.notify_all()
    finally:
        srv.close()
        try:
            os.unlink(sock_path)
        except OSError:
            pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--port', default='auto', help='QRTR port of UIMRMT, or auto')
    ap.add_argument('--node', type=int, default=0)
    ap.add_argument('--slot', type=int, default=2, help='UIM Remote slot (2 works on surya)')
    ap.add_argument('--euicc', default='/tmp/freeEUICC/target/release/freeeuicc')
    ap.add_argument('--state', default='/tmp/euicc_state')
    ap.add_argument('--log', default='/tmp/uim_remote.log')
    ap.add_argument('--status-file', default='/tmp/vibeos-esim-status.txt')
    ap.add_argument('--control-socket', default='')
    args = ap.parse_args()

    log = open(args.log, 'a', buffering=1)

    def say(*a):
        s = ' '.join(str(x) for x in a)
        print(s, flush=True)
        log.write(s + '\n')

    port = args.port
    if port == 'auto':
        port = find_uimrmt_port()
        if port is None:
            say('UIMRMT service not found; use --port')
            return 1
    port = int(port)
    say('UIMRMT QRTR port', port)
    qmi = QmiUimRemote(port, args.node)
    euicc = EuiccShell(args.euicc, args.state)
    say('eUICC ATR', euicc.atr.hex(), 'EID', euicc.eid)

    slot = args.slot
    stop = False

    def on_stop(signum, frame):
        nonlocal stop
        stop = True

    status_requested = False
    card_cond = threading.Condition()
    card_busy = [False]
    server_stop = threading.Event()
    control_thread = None

    def on_status(signum, frame):
        nonlocal status_requested
        status_requested = True

    signal.signal(signal.SIGTERM, on_stop)
    signal.signal(signal.SIGINT, on_stop)
    signal.signal(signal.SIGUSR1, on_status)

    if args.control_socket:
        control_thread = threading.Thread(target=control_server,
                                         args=(args.control_socket, euicc, card_cond, card_busy, server_stop),
                                         daemon=True)
        control_thread.start()

    # Offer the card: connection available on the slot.
    qmi.event(EV_CONN_AVAILABLE, slot)
    say('offered card on slot', slot)
    qmi.sock.settimeout(0.5)

    # Socket loop.  Indications are QMI messages with flags=4.
    while not stop:
        if status_requested:
            with card_cond:
                if not card_busy[0]:
                    status_requested = False
                    try:
                        lines = euicc.status()
                        with open(args.status_file, 'w') as f:
                            f.write('\n'.join(lines) + '\n')
                    except Exception as e:
                        say('status error', e)
        try:
            data, addr = qmi.sock.recvfrom(4096)
        except socket.timeout:
            continue
        except OSError as e:
            if not stop:
                say('socket error', e)
            break
        if len(data) < 7:
            continue
        flags, txid, msg, tlv_len = struct.unpack_from('<BHHH', data, 0)
        tlvs = parse_tlvs(data[7:7 + tlv_len])
        if flags != 4:
            continue
        if msg == MSG_CONNECT_IND:
            say('CONNECT_IND')
            qmi.event(EV_CARD_RESET, slot, euicc.atr)
        elif msg == MSG_CARD_POWER_UP_IND:
            say('CARD_POWER_UP_IND')
            qmi.event(EV_CARD_RESET, slot, euicc.atr)
        elif msg == MSG_CARD_RESET_IND:
            say('CARD_RESET_IND')
            euicc.reset()
            qmi.event(EV_CARD_RESET, slot, euicc.atr)
        elif msg == MSG_CARD_POWER_DOWN_IND:
            say('CARD_POWER_DOWN_IND')
        elif msg == MSG_DISCONNECT_IND:
            say('DISCONNECT_IND')
            qmi.event(EV_CARD_REMOVED, slot)
            qmi.event(EV_CONN_UNAVAILABLE, slot)
        elif msg == MSG_APDU:
            d = dict(tlvs)
            apdu_slot = struct.unpack('<I', d.get(0x01, b'\0\0\0\0'))[0]
            apdu_id = struct.unpack('<I', d.get(0x02, b'\0\0\0\0'))[0]
            cmd = d.get(0x03, b'')
            if len(cmd) < 2:
                qmi.apdu_response(apdu_slot, apdu_id, b'', 1)
                continue
            n = struct.unpack_from('<H', cmd, 0)[0]
            tpdu = cmd[2:2 + n]
            resp = None
            error = None
            with card_cond:
                while card_busy[0] and not stop:
                    card_cond.wait(0.2)
                if stop:
                    break
                try:
                    resp = euicc.apdu(tpdu)
                    if resp is None:
                        raise RuntimeError('eUICC gave no response')
                    while not euicc.err.empty():
                        euicc.err.get_nowait()
                    resp = bytes.fromhex(resp)
                except Exception as e:
                    error = e
            if error is not None:
                say('APDU error', tpdu.hex(), error)
                qmi.apdu_response(apdu_slot, apdu_id, b'', 1)
            else:
                qmi.apdu_response(apdu_slot, apdu_id, resp, 0)
                say('APDU', tpdu.hex(), '->', resp.hex())

    server_stop.set()
    if control_thread is not None:
        control_thread.join(timeout=1.0)
    # Release the card first: the modem's remote-SIM state must not keep the
    # software eUICC locked if the modem does not answer the disconnect.
    euicc.close()
    try:
        qmi.event(EV_CARD_REMOVED, slot)
        qmi.event(EV_CONN_UNAVAILABLE, slot)
        say('card removed')
    except Exception as e:
        say('disconnect error', e)
    qmi.close()


if __name__ == '__main__':
    main()
