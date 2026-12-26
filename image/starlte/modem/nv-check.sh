#!/bin/sh
# nv-check.sh: before a CP boot, the NV copy in /var/lib/exynos-cp checked whole
# (a file system repair may have touched it). Its own nv_data.bin.md5 (cpd
# keeps it after each NV write: MD5 of the data and "Samsung_Android_RIL"),
# else EFS's (read only, debugfs), must vouch for it. A copy that does not
# match is moved aside (0600, on the phone only) and imported again from EFS
# (nv-import.sh). Prints only "ok", "re-imported" or why not; never the data.
set -u
P=/var/lib/exynos-cp; N=$P/nv_data.bin; EFS=/dev/disk/by-partlabel/EFS
here=$(dirname "$0")
[ -s $N ] || exec sh $here/nv-import.sh
H=$( { cat $N; printf Samsung_Android_RIL; } | md5sum | cut -c1-32)
W=$(tr -d '\n\r ' < $N.md5 2>/dev/null | tr A-F a-f)
[ ${#W} = 32 ] || W=$(debugfs -R "cat /nv_data.bin.md5" $EFS 2>/dev/null | tr -d '\n\r ' | tr A-F a-f)
if [ "$H" = "$W" ]; then
	echo "NV copy ok"
	exit 0
fi
umask 077
mv -f $N $P/nv_data.bin.bad-$(date +%Y%m%d%H%M%S)
rm -f $N.md5
echo "NV copy did not match its checksum: moved aside, importing again from EFS"
sh $here/nv-import.sh
