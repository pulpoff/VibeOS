#!/bin/bash
# package.sh MODELS FRONT [MODULE.ko]: on the phone, after build.sh: out/vibeos-npu-s10e_VERSION_arm64.deb, which
# holds the service, its models and what tells Vibe about them.
#   MODELS  lfm3.bin, npu.pack, hear.bin, voice-ru.tvq, voice-en.tvq (README.md says how they are made)
#   FRONT   the Russian text's files from tiny-voca-ru: stress.txt.gz, accent.onnx, omograph.onnx, omograph_vocab.txt.gz
#   MODULE  the driver, for a phone whose kernel package has none yet; it goes with the running kernel
set -euo pipefail
M=$(realpath "$1") R=$(realpath "$2") K=${3:+$(realpath "$3")}
cd "$(dirname "$0")"
mkdir -p out; O=$(realpath out) V=${VERSION:-0.2.0} D=$O/deb
rm -rf "$D"; mkdir -p "$D"/{DEBIAN,usr/lib/vibeos-npu-s10e,usr/lib/systemd/system,usr/share/vibeos-npu-s10e,usr/share/doc/vibeos-npu-s10e}
S=$D/usr/share/vibeos-dictate; mkdir -p "$S"/{brain,models/parakeet-npu-{en,ru},voices/{en,ru}/tiny-voca-npu}
install -m 755 $O/serve prepare "$D/usr/lib/vibeos-npu-s10e/"
install -m 644 $O/runtime.ncp "$D/usr/lib/vibeos-npu-s10e/"
install -m 644 vibeos-npu-s10e.service vibeos-npu-s10e-prepare.service vibeos-npu-s10e.socket "$D/usr/lib/systemd/system/"
install -m 644 LICENCES.md "$D/usr/share/doc/vibeos-npu-s10e/copyright"
for f in lfm3.bin npu.pack voice-ru.tvq voice-en.tvq; do ln "$(realpath "$M/$f")" "$D/usr/share/vibeos-npu-s10e/$f" 2>/dev/null || cp "$(realpath "$M/$f")" "$D/usr/share/vibeos-npu-s10e/$f"; done
MODELS=$M $O/serve --hollow "$D/usr/share/vibeos-npu-s10e/hear.bin"
U='"url": "http://vibeos-npu/v1"'
echo "{ $U, \"title\": \"LFM3 1.7B\", \"licence\": \"LFM Open License 1.0\", \"model\": \"lfm3-1.7b\" }" > "$S/brain/npu.json"
for l in en ru; do
	echo "{ $U, \"title\": \"Parakeet TDT 0.6B v3\", \"licence\": \"CC BY 4.0\" }" > "$S/models/parakeet-npu-$l/npu.json"
	echo "{ $U, \"title\": \"tiny-voca\", \"licence\": \"Apache 2.0\", \"voice\": \"$l\", \"voices\": [\"F\", \"M\"] }" > "$S/voices/$l/tiny-voca-npu/npu.json"
done
install -m 644 "$R"/{stress.txt.gz,accent.onnx,omograph.onnx,omograph_vocab.txt.gz} "$S/voices/ru/tiny-voca-npu/"
[ -z "$K" ] || install -Dm 644 "$K" "$D/usr/lib/modules/$(uname -r)/updates/exynos9820-npu.ko"
cat > "$D/DEBIAN/control" <<C
Package: vibeos-npu-s10e
Version: $V
Architecture: arm64
Maintainer: pulpoff <40654959+pulpoff@users.noreply.github.com>
Section: sound
Priority: optional
Installed-Size: $(du -skx "$D/usr" | cut -f1)
Depends: libc6
Enhances: vibeos-vibe
Description: Vibe's models on the Galaxy S10e's neural processor
 Speech to text (Parakeet), a chat model (LFM3 1.7B) and a voice (tiny-voca) that
 run on the phone's own neural processor, in Russian and English. Vibe uses the
 first and the last as soon as they are here; the chat model is chosen in its
 settings, under Chat model, This phone.
C
cat > "$D/DEBIAN/postinst" <<'C'
#!/bin/sh
set -e
# (the package manager writes holes as zeros)
fallocate -d /usr/share/vibeos-npu-s10e/hear.bin 2>/dev/null || :
! command -v depmod > /dev/null || depmod
systemctl daemon-reload
systemctl enable --now vibeos-npu-s10e.socket
C
cat > "$D/DEBIAN/prerm" <<'C'
#!/bin/sh
set -e
systemctl disable --now vibeos-npu-s10e.socket vibeos-npu-s10e.service vibeos-npu-s10e-prepare.service 2>/dev/null || :
C
cat > "$D/DEBIAN/postrm" <<'C'
#!/bin/sh
set -e
systemctl daemon-reload || :
! command -v depmod > /dev/null || depmod
[ "$1" != purge ] || rm -rf /var/lib/vibeos-npu-s10e /usr/lib/firmware/NPU.bin
C
chmod 755 "$D"/DEBIAN/{postinst,prerm,postrm}
dpkg-deb --root-owner-group -Zzstd -z3 -b "$D" "$O/vibeos-npu-s10e_${V}_arm64.deb"
rm -rf "$D"
