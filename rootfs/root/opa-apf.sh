#!/bin/sh
# opa-apf.sh [ADDR] -- print "<opa.txt address> <callback>" of the audio server's acoustic
# profile loader, from other/opa_apf.txt (written by linuxhandover together with opa.txt:
# <address> <session> <stub> <callback> <last method>; NOTES-modem-audio.md 12.24).
# Without ADDR: the only loader whose last method was 22 (a named setting); startuphandler's
# has 21 (its profile load). Fails unless exactly one line fits, the same object is in
# opa.txt and both files are from the same scan: a wrong callback hangs the modem.
M=$(awk '$1 == "/dev/mspblk0p1" { print $2; exit }' /proc/mounts)
T=
if [ -z "$M" ]; then
	T=$(mktemp -d)
	mount -o ro /dev/mspblk0p1 "$T" || exit 1
	M=$T
fi
D=$M/other
R=1
if [ ! -s "$D/opa_apf.txt" ]; then
	echo "no other/opa_apf.txt (or an empty one): needs a linuxhandover that writes it" >&2
else
	AGE=$(($(stat -c %Y "$D/opa_apf.txt") - $(stat -c %Y "$D/opa.txt")))
	LINES=$(tr -d "\r" < "$D/opa_apf.txt" | awk -v a="$1" '/^#/ { next } a ? $1 == a : $5 == 22')
	if [ $AGE -lt -2 ] || [ $AGE -gt 60 ]; then
		echo "opa_apf.txt and opa.txt are not from the same scan ($AGE s apart)" >&2
	elif [ "$(echo "$LINES" | grep -c .)" != 1 ]; then
		echo "not exactly one loader fits in opa_apf.txt:" >&2
		cat "$D/opa_apf.txt" >&2
	else
		set -- $LINES
		if tr -d "\r" < "$D/opa.txt" | grep -q "^$1 7e23dfe6[0-9a-f]* $2 $3"; then
			case $4 in
			28??????) echo "$1 $4"; R=0 ;;
			*) echo "callback $4 is not a modem address" >&2 ;;
			esac
		else
			echo "object $1 $2 $3 is not in opa.txt" >&2
		fi
	fi
fi
[ -n "$T" ] && umount "$T" && rmdir "$T"
exit $R
