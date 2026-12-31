#!/bin/sh
# program.sh CLANG LD.LLD PYTHON SOURCE_DIR PRIVATE_DIR NAME OUTPUT: one program for the DSP (NAME_skel.c), by clang's Hexagon target
set -e
clang=$1 ld=$2 python=$3 src=$4 tmp=$5 name=$6 out=$7
mkdir -p "$tmp"
for kernel in mkq4 mkq4n; do "$python" "$src/dsp/$kernel.py" "$tmp"; done
"$clang" --target=hexagon -mcpu=hexagonv65 -mhvx=v65 -mhvx-length=128B -O3 -G0 -fPIC -ffreestanding -fno-builtin -ffp-contract=off -Wall -Wno-empty-body \
	-I"$src/dsp/dspinc" -I"$tmp" -c "$src/dsp/${name}_skel.c" -o "$tmp/$name.o"
# -rpath spare: a dynamic entry that hexver.py turns into the version tag the DSP's loader asks for
"$ld" -m hexagonelf -shared --hash-style=sysv -z max-page-size=4096 -z norelro -Bsymbolic -T "$src/dsp/two.ld" -rpath spare \
	-soname "lib${name}_skel.so" "$tmp/$name.o" -o "$out"
"$python" "$src/dsp/hexver.py" "$out"
