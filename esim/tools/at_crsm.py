#!/usr/bin/env python3
"""Send AT+CRSM to a Samsung Exynos CP AT port (S10e, /dev/wwan0at0).

The exynos-cpd on the S10e implements +CRSM by translating it to SEC_RSIM_ACCESS
(IPC 0x05:0x05).  The stock exynos-cpd only uses the USIM ADF (7FFF) and the MF (3F00);
this tool sends the optional <pathid> argument that our patched exynos-cpd understands:
  AT+CRSM=176,<fid>,0,0,<len>,7F20   # read EF under GSM ADF
  AT+CRSM=176,<fid>,0,0,<len>,7FFF   # read EF under USIM ADF

Examples:
  sudo python3 at_crsm.py 176 28423 0 0 9 7FFF   # EF_IMSI
  sudo python3 at_crsm.py 176 12258 0 0 10       # EF_ICCID (MF)
  sudo python3 at_crsm.py 192 28448 0 0 0 7F20   # EF_KEYS attributes (GSM ADF)
"""
import os
import select
import sys
import time

PORT = '/dev/wwan0at0'


def send(fd, cmd, timeout=2.0):
    os.write(fd, (cmd + '\r').encode())
    end = time.time() + timeout
    out = b''
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.1)
        if r:
            try:
                data = os.read(fd, 4096)
                out += data
                if b'OK' in out or b'ERROR' in out or b'+CME' in out:
                    break
            except BlockingIOError:
                pass
    return out.decode(errors='replace')


def main():
    if len(sys.argv) < 6:
        print(__doc__)
        return 2
    cmd, fid, p1, p2, p3 = sys.argv[1:6]
    path = sys.argv[6] if len(sys.argv) > 6 else None
    at = 'AT+CRSM=%s,%s,%s,%s,%s' % (cmd, fid, p1, p2, p3)
    if path:
        at += ',' + path
    fd = os.open(PORT, os.O_RDWR | os.O_NONBLOCK)
    try:
        print(send(fd, at))
    finally:
        os.close(fd)
    return 0


if __name__ == '__main__':
    sys.exit(main())
