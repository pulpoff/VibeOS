#!/bin/bash
# build.sh: on the phone itself: the DSP's program (clang with the Hexagon target, lld) and the server (gcc). Output in out/
set -e; cd "$(dirname "$0")/dsp"; mkdir -p ../out/root/dsp/cdsp ../out/llm; python3 mkq4.py; python3 mkq4n.py
clang --target=hexagon -mcpu=hexagonv65 -mhvx=v65 -mhvx-length=128B -O3 -G0 -fPIC -ffreestanding -fno-builtin -ffp-contract=off -Idspinc -Wall -c llm_skel.c -o ../out/llm_skel.o
ld.lld -m hexagonelf -shared --hash-style=sysv -z max-page-size=4096 -z norelro -Bsymbolic -T two.ld -rpath spare -soname libllm_skel.so ../out/llm_skel.o -o ../out/root/dsp/cdsp/libllm_skel.so
python3 hexver.py ../out/root/dsp/cdsp/libllm_skel.so
gcc -O2 -Wall -o ../out/serve serve.c ../engine/tok.c $(pkg-config --cflags --libs gdk-pixbuf-2.0) -lm
