#!/bin/sh
# nv-import.sh: this phone's modem NV data, copied once from EFS into
# /var/lib/exynos-cp (0600), the copy the CP boots with and writes to.
# EFS is never mounted and never written: debugfs opens it read-only.
# Used only when EFS's nv_data.bin.md5 (MD5 of the data and
# "Samsung_Android_RIL") vouches for it. Undo: rm -r /var/lib/exynos-cp
set -u
EFS=/dev/disk/by-partlabel/EFS
P=/var/lib/exynos-cp
[ -b $EFS ] || { echo "no EFS partition"; exit 1; }
[ -s $P/nv_data.bin ] && { echo "already there"; exit 0; }
umask 077
mkdir -p $P
N=$P/.nv_data.bin.new
rm -f $N
debugfs -R "dump /nv_data.bin $N" $EFS > /dev/null 2>&1
W=$(debugfs -R "cat /nv_data.bin.md5" $EFS 2> /dev/null | tr -d '\n\r ' | tr A-F a-f)
H=$( { cat $N 2> /dev/null; printf Samsung_Android_RIL; } | md5sum | cut -c1-32)
if [ -s $N ] && [ ${#W} = 32 ] && [ "$H" = "$W" ]; then
	mv $N $P/nv_data.bin; sync
	echo "NV copied, $(stat -c %s $P/nv_data.bin) bytes, its checksum matches"
else
	rm -f $N; echo "no NV in EFS that its checksum vouches for (md5 ${#W} chars)"; exit 1
fi
