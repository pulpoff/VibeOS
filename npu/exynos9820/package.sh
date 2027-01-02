#!/bin/bash
# package.sh: on the phone, after build.sh, the Debian packages in out/. None of them is built by VibeOS's own build: the models are not in the repository
#   package.sh engine                 vibeos-npu-s10e, for the archive: needs VibeOS 0.3.3, and waits for a kernel with the driver (prepare). It has no Breaks
#                                     and no Depends on vibeos-device-s10e: the one lets apt remove the phone's kernel, the other brings it to other phones
#   package.sh engine MODULE.ko       the same for this phone alone: brings the driver for the running kernel, asks for neither. ~here is in its version
#   package.sh models MODELS FRONT    vibe-llm-lfm3-s10e, vibe-stt-parakeet-s10e, vibe-tts-tiny-voca-s10e
#       MODELS  lfm3.bin, lfm3.pack; hear.rest, hear.pack; voice-ru.tvq, voice-en.tvq, voice.pack (README.md says how they are made)
#       FRONT   the Russian text's files from tiny-voca-ru: stress.txt.gz, accent.onnx, omograph.onnx, omograph_vocab.txt.gz
#   package.sh pictures MODELS        vibe-img-sdxs-s10e: draw.bin (draw/pack.py) and draw.bin.chip (draw makes it at its first start)
set -euo pipefail
umask 022
what=${1:?engine, models or pictures} A=${2:+$(realpath "$2")} B=${3:+$(realpath "$3")}
cd "$(dirname "$0")"
VERSION=0.3.1 MODELS_VERSION=1.0 DATE=${DATE:-$(date +%F)} M=vibeos-npu-s10e
MAINTAINER=$(sed -n 's/^Maintainer: //p' ../../debian/control 2>/dev/null | head -1); MAINTAINER=${MAINTAINER:-pulpoff <40654959+pulpoff@users.noreply.github.com>}
mkdir -p out; O=$(realpath out)
export SOURCE_DATE_EPOCH; SOURCE_DATE_EPOCH=$(date -d "$DATE" +%s)

start() {		# start PACKAGE VERSION: its directory, D, with its documents
	P=$1 V=$2 D=$O/$1.d; rm -rf "$D"; mkdir -p "$D"/{DEBIAN,usr/share/doc/$P}
	install -m 644 package/$P/copyright "$D/usr/share/doc/$P/copyright"
	printf '%s (%s) unstable; urgency=medium\n\n  * See https://github.com/pulpoff/vibeos/tree/main/npu/exynos9820\n\n -- %s  %s\n' $P $V "$MAINTAINER" "$(LC_ALL=C date -Rd "$DATE")" | gzip -9n > "$D/usr/share/doc/$P/changelog.Debian.gz"
}
finish() {		# the control files and the package
	find "$D/usr" -exec touch -hd "$DATE" {} +
	(cd "$D" && find usr -type f -print0 | sort -z | xargs -0 md5sum) > "$D/DEBIAN/md5sums"; chmod 644 "$D/DEBIAN/md5sums"
	sed "s|@VERSION@|$V|; s|@MAINTAINER@|$MAINTAINER|; s|@SIZE@|$(du -skx --apparent-size "$D/usr" | cut -f1)|; s|@LIBC@|${LIBC:-}|" package/$P/control > "$D/DEBIAN/control"
	[ -z "${HERE:-}" ] || sed -i '/^Depends:/s/, libvibeos-speech-1-0 ([^)]*)//' "$D/DEBIAN/control"
	# level 1: the weights are compressed already, level 9 takes four times as long for one hundredth less
	local f=$O/${P}_${V}_$(sed -n 's/^Architecture: //p' "$D/DEBIAN/control").deb
	dpkg-deb --root-owner-group --threads-max=1 -Zzstd -z1 -b "$D" "$f"; rm -rf "$D"; ls -l "$f"
}
shown() {		# shown ID COLOUR DOWNLOAD: its entry and its icon in Software
	install -d "$D"/usr/share/{metainfo,icons/hicolor/scalable/apps}
	sed "s|@VERSION@|$V|; s|@DATE@|$DATE|; s|@DOWNLOAD@|$3|" package/$P/metainfo.xml > "$D/usr/share/metainfo/$1.metainfo.xml"
	sed "s|@COLOUR@|$2|g" ../../tools/iconpack-vibeos/speech/speech-pack.svg.in > "$D/usr/share/icons/hicolor/scalable/apps/$1.svg"
}
model() { install -d "$D/usr/share/$M"; for f; do cp --reflink=auto "$A/$f" "$D/usr/share/$M/${f/%.rest/.bin}"; chmod 644 "$D/usr/share/$M/${f/%.rest/.bin}"; done; }
# seen DIRECTORY NAME JSON: Vibe looks for DIRECTORY/npu.json, a link that leads somewhere only while this phone's processor can be used (prepare)
seen() {
	install -d "$D/usr/share/$M/vibe" "$D/usr/share/vibeos-dictate/$1"
	echo "{ \"url\": \"http://vibeos-npu/v1\", $3 }" > "$D/usr/share/$M/vibe/$2.json"
	ln -s /run/vibeos-npu/ready/$2.json "$D/usr/share/vibeos-dictate/$1/npu.json"
}

case $what in
engine)
	HERE=$A; start $M "$VERSION${HERE:+~here}"
	install -Dm 755 -t "$D/usr/lib/$M" $O/serve $O/draw prepare; install -Dm 644 -t "$D/usr/lib/$M" $O/runtime.ncp $O/order.f32
	install -Dm 644 -t "$D/usr/lib/systemd/system" $M.service $M-prepare.service $M.socket
	[ -z "$HERE" ] || install -Dm 644 "$HERE" "$D/usr/lib/modules/$(uname -r)/updates/exynos9820-npu.ko"
	install -m 755 package/$M/{postinst,prerm,postrm} "$D/DEBIAN/"; install -m 644 package/$M/triggers "$D/DEBIAN/"
	T=$(mktemp -d); mkdir $T/debian; echo "Source: $M" > $T/debian/control; LIBC=$(cd $T && dpkg-shlibdeps -O -e"$O/serve" 2>/dev/null | sed -n 's/^shlibs:Depends=//p'); rm -r "$T"
	finish ;;
models)
	start vibe-stt-parakeet-s10e $MODELS_VERSION; model hear.rest hear.pack
	for l in en ru; do seen models/parakeet-npu-$l parakeet '"title": "Parakeet TDT 0.6B v3", "licence": "CC BY 4.0"'; done
	shown top.vibeos.SpeechS10eParakeet '#283593' "324 MB"; finish

	start vibe-tts-tiny-voca-s10e $MODELS_VERSION; model voice-ru.tvq voice-en.tvq voice.pack
	for l in en ru; do seen voices/$l/tiny-voca-npu tiny-voca-$l "\"title\": \"tiny-voca\", \"licence\": \"Apache 2.0\", \"voice\": \"$l\", \"voices\": [\"F\", \"M\"]"; done
	install -m 644 "$B"/{stress.txt.gz,accent.onnx,omograph.onnx,omograph_vocab.txt.gz} "$D/usr/share/vibeos-dictate/voices/ru/tiny-voca-npu/"
	install -m 644 package/licences/{tiny-voca-ru-NOTICE,ruaccent} "$D/usr/share/doc/$P/"
	shown top.vibeos.SpeechS10eVoices '#00695C' "27 MB"; finish

	start vibe-llm-lfm3-s10e $MODELS_VERSION; model lfm3.bin lfm3.pack
	install -m 644 package/licences/LFM-Open-License-1.0 "$D/usr/share/doc/$P/"
	shown top.vibeos.ChatS10eLfm3 '#4E342E' "1.8 GB"; finish ;;
pictures)
	start vibe-img-sdxs-s10e $MODELS_VERSION; model draw.bin draw.bin.chip; install -d "$D/usr/share/$M/vibe"; echo '{ "url": "http://vibeos-npu/v1", "title": "SDXS", "licence": "Open RAIL++-M" }' > "$D/usr/share/$M/vibe/draw.json"
	install -m 644 package/licences/CreativeML-Open-RAIL++-M "$D/usr/share/doc/$P/"
	shown top.vibeos.PicturesS10eSdxs '#AD1457' "${IMG_SIZE:-500 MB}"; finish ;;
*) echo "engine, models or pictures" >&2; exit 2 ;;
esac
