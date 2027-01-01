#!/bin/sh
# scalar.sh libsay_skel.so: the DSP makes the sound of a sentence without holding a vector unit, so none of its instructions may be in there
set -e
code=$(llvm-objdump -d --disassemble-symbols=tts_pull "$1")
[ "$(echo "$code" | wc -l)" -gt 500 ] || { echo "tts_pull is not in $1"; exit 1; }
if echo "$code" | grep -E 'vmem|[^a-z]v[0-9]+(:[0-9]+)?(\.[a-z]+)?( |,|\)|$)' | grep -v 'vasr\|vxtract'; then echo "a vector unit would be needed"; exit 1; fi
echo ok
