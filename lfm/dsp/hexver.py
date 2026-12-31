#!/usr/bin/env python3
# hexver.py FILE: turns the unused DT_RUNPATH entry into DT_HEXAGON_VER = 3, as the maker's linker writes it
import struct, sys
p = sys.argv[1]; d = bytearray(open(p, 'rb').read())
phoff, = struct.unpack_from('<I', d, 28); phn, = struct.unpack_from('<H', d, 44); done = 0
for i in range(phn):
    t, off, va, pa, fs, ms, fl, al = struct.unpack_from('<8I', d, phoff + 32 * i)
    if t == 2:
        for o in range(off, off + fs, 8):
            if struct.unpack_from('<I', d, o)[0] in (0x1d, 0xf):
                struct.pack_into('<II', d, o, 0x70000001, 3); done = 1
assert done, 'no spare entry'
open(p, 'wb').write(d)
