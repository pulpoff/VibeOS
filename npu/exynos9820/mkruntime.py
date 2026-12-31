#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""mkruntime.py: m7.c -> runtime.ncp, the container in which the NPU's firmware loads a program for its Cortex-M7 (header version 9). Needs clang (any
host: it has the ARM target). runtime.ncp is kept in the repository, so that a phone can build the rest with gcc alone."""
import struct, subprocess
subprocess.check_call('clang --target=thumbv7em-none-eabi -mcpu=cortex-m7 -O2 -ffreestanding -fno-jump-tables -mexecute-only -fno-unwind-tables -c m7.c -o m7.o'.split())
d = open('m7.o', 'rb').read(); so = struct.unpack_from('<I', d, 32)[0]; n, si = struct.unpack_from('<HH', d, 48); S = [struct.unpack_from('<10I', d, so + 40 * i) for i in range(n)]
name = lambda s: d[S[si][4] + s[0]:].split(b'\0')[0].decode()
text = [s for s in S if name(s).startswith('.text') and s[5]]; assert len(text) == 1 and not any(name(s).startswith('.rel.text') for s in S)
pad = lambda b, a: bytes(b) + bytes(-len(b) % a)
code = pad(d[text[0][4]:text[0][4] + text[0][5]], 16); HDR = 0x88
# address vectors (five: the four memory banks and our control words), memory vectors, one group, one chunk
av = b''.join(struct.pack('<4I', i, 0, 0, 4096 if i == 4 else 0) for i in range(5)); mv = b''.join(struct.pack('<8I', 0 if i == 4 else 2, 0, 0, 0, 0, 0, 0, i) for i in range(5))
gv = struct.pack('<14I', 0, 0, 0, len(code), 0, 0, 1, 0, 1, 1, 0, len(code), len(code), 0); cv = struct.pack('<4I', 0, 0, len(code), 1)
o_av = HDR; o_mv = o_av + len(av); o_gv = o_mv + len(mv); o_cv = o_gv + len(gv); hdr = o_cv + len(cv); body_at = (hdr + 127) // 128 * 128; body = pad(code, 128)
h = struct.pack('<23I', 0x0C0FFEE0, 9, hdr, 8, 77, 0, 0, 0, 0, 0, o_av, 5, o_mv, 5, o_cv, 1, o_gv, 1, 0, body_at, len(body), hdr, 0) + bytes(40) + struct.pack('<I', 0xC0DEC0DE)
open('runtime.ncp', 'wb').write(pad(h + av + mv + gv + cv, 128) + body); print('Cortex-M7 program: %d bytes' % text[0][5])
