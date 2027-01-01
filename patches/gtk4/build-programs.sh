#!/bin/sh
# build-programs.sh GTK-SOURCE OUTDIR: GTK's pixel programs for Vulkan with the patch here, to lay over an installed
# GTK of the same version without building GTK (see README.md). GTK-SOURCE is Debian's, unpacked; needs glslc and python3.
set -eu
T=$(cd "$(dirname "$0")" && pwd); SRC=$1; OUT=$2
W=$(mktemp -d); trap 'rm -rf "${W:?}"' EXIT
mkdir -p "$W/gsk/gpu" "$W/i" "$OUT/vulkan"
cp -r "$SRC/gsk/gpu/shaders" "$W/gsk/gpu/"
cat "$T"/0001-*.patch | patch -s -d "$W" -p1
S=$W/gsk/gpu/shaders
for f in "$S"/gskgpu*.glsl; do b=$(basename "$f" .glsl); python3 "$S/generate-glsl-interface.py" --generate-glsl "$f" > "$W/i/${b}instance.glsl"; done
c() { ${GLSLC:-glslc} -std=450 --target-env=vulkan1.0 "-I$S" "-I$W/i" "$@"; }	# as GTK's meson.build does
for f in "$S"/gskgpu*.glsl; do
	b=$OUT/vulkan/$(basename "$f" .glsl)
	c -fshader-stage=vertex -DGSK_VERTEX_SHADER=1 "$f" -o "$b.vert.spv"
	c -fshader-stage=fragment -DGSK_FRAGMENT_SHADER=1 "$f" -o "$b.frag.spv"
	c -fshader-stage=fragment -DGSK_FRAGMENT_SHADER=1 -DGSK_VULKAN_HAS_CLIP_MASK "$f" -o "$b-clipmask.frag.spv"
done
sed -n "s/.*version: '\([0-9.]*\)'.*/\1/p" "$SRC/meson.build" | head -1 > "$OUT/version"
echo "$(ls "$OUT/vulkan" | wc -l) programs for GTK $(cat "$OUT/version") in $OUT"
