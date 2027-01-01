#!/usr/bin/env python3
"""Unit tests for the QMI UIM Remote wire helpers (no hardware needed)."""
import importlib.util
import os
import struct
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
BRIDGE = os.path.join(HERE, '..', 'bridge', 'uim_remote_bridge.py')
spec = importlib.util.spec_from_file_location('uim_remote_bridge', BRIDGE)
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)


class TlvTests(unittest.TestCase):
    def test_roundtrip(self):
        tlvs = m.tlv(0x01, struct.pack('<II', 1, 2)) + m.tlv(0x10, b'\x02\x3b\x00')
        parsed = m.parse_tlvs(tlvs)
        self.assertEqual(parsed[0][0], 0x01)
        self.assertEqual(struct.unpack('<II', parsed[0][1]), (1, 2))
        self.assertEqual(parsed[1], (0x10, b'\x02\x3b\x00'))

    def test_event_encoding(self):
        self.assertEqual(m.tlv(0x01, struct.pack('<II', 1, 2)),
                 b'\x01\x08\x00' + struct.pack('<II', 1, 2))

    def test_apdu_response_segments(self):
        class FakeQmi(m.QmiUimRemote):
            def __init__(self):
                self.calls = []
            def request(self, msg, tlvs=b'', timeout=5.0):
                self.calls.append((msg, tlvs))
                return []
        q = FakeQmi()
        q.apdu_response(2, 7, b'\x90\x00')
        self.assertEqual(len(q.calls), 1)
        msg, tlvs = q.calls[0]
        self.assertEqual(msg, m.MSG_APDU)
        d = dict(m.parse_tlvs(tlvs))
        self.assertEqual(struct.unpack('<H', d[0x01])[0], 0)
        self.assertEqual(struct.unpack('<I', d[0x02])[0], 2)
        self.assertEqual(struct.unpack('<I', d[0x03])[0], 7)
        total, off = struct.unpack('<II', d[0x10])
        self.assertEqual((total, off), (2, 0))
        n = struct.unpack('<H', d[0x11][:2])[0]
        self.assertEqual(d[0x11][2:2 + n], b'\x90\x00')


if __name__ == '__main__':
    unittest.main()
