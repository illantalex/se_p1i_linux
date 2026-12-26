#!/bin/sh
# ear-chan.sh on|off -- EXPERIMENT: the modem's own sound in the earpiece (NOTES-modem-audio.md
# 12.28), after "ROUTE=0 ear-path.sh on": opens the downlink channel (method 19, with this boot's
# callback from other/opa_chan.txt). The DSP's sound stops while it is open. off closes it.
# Not through the modem service, which is stopped meanwhile. DRY=1 prints the requests only.
cd "$(dirname "$0")" || exit 1
# The audio manager's own IAudioDevice, not a profile loader's: session 6a502ca8 in every
# trace and dump so far
M=$(awk '$1 == "/dev/mspblk0p1" { print $2; exit }' /proc/mounts)
[ -n "$M" ] || { echo "the card is not mounted" >&2; exit 1; }
DEV=$(tr -d "\r" < "$M/other/opa.txt" | awk '$2 ~ /^7e23dfe6/ && $3 == "6a502ca8" { print $1 }')
if [ "$(echo "$DEV" | grep -c .)" != 1 ] ||
   tr -d "\r" < "$M/other/opa_apf.txt" | grep -v '^#' | grep -q "^$DEV "; then
	echo "the audio manager's IAudioDevice (session 6a502ca8) not found in opa.txt" >&2
	exit 1
fi
# The downlink requester's callback: only from the same scan as opa.txt, for this device
chan() {
	C=$M/other/opa_chan.txt
	AGE=$(($(stat -c %Y "$C") - $(stat -c %Y "$M/other/opa.txt"))) || return 1
	[ $AGE -ge -2 ] && [ $AGE -le 60 ] || { echo "opa_chan.txt and opa.txt: $AGE s apart" >&2; return 1; }
	CB=$(tr -d "\r" < "$C" | awk -v a="$DEV" '$1 == a && $2 == "6a502ca8" && $5 == "down" { print $4 }')
	case $CB in
	28??????) ;;
	*) echo "no single downlink callback in opa_chan.txt" >&2; return 1 ;;
	esac
}
# Method 19: the modem makes an IAudioChannel object and first asks this side for a handle
# for it (channel 21: 4, session, its request id, 0, the IID, the object's stub). Answered as
# by Symbian (channel 21: 5, 0, that id, the handle), it completes method 19 with status 0
# and the handle, which stands for the channel in later requests (IToneManager method 8)
HANDLE="80 a8 5f 6a"
openchan() {
	OUT=$(./opa.sh "$DEV" 19 "$@")
	echo "$OUT"
	[ "$DRY" = 1 ] && return
	ID=$(echo "$OUT" | sed -n 's/.* rx ch21: 00 04 00 00 00 a8 2c 50 6a \(.. .. .. ..\) 00 00 00 00 70 aa d5 d5 .*/\1/p')
	STUB=$(echo "$OUT" | sed -n 's/.* rx ch21: 00 04 .* 70 aa d5 d5 ea db 4c fe be ad 16 7a 17 f8 5d 95 \(.. .. .. ..\) .*/\1/p')
	[ -n "$ID" ] || { echo "no request for a channel handle from the modem: stopping" >&2; exit 1; }
	OUT=$(p1imodem raw 15 00 05 00 00 00 00 00 00 00 $ID $HANDLE)
	echo "$OUT"
	echo "$OUT" | grep -q "rx ch22: 00 09 00 00 00 00 00 00 00 .* $HANDLE" &&
		echo "$STUB" > /run/ear-chan && return
	echo "the channel did not open: stopping" >&2
	exit 1
}
# Release the channel (channel 21: 10, session, an id, the handle, the stub; answer: 11, 0, ...)
closechan() {
	[ -s /run/ear-chan ] || return 0
	STUB=$(cat /run/ear-chan)
	MSG="15 00 0a 00 00 00 a8 2c 50 6a a8 2c 50 6a $HANDLE $STUB"
	[ "$DRY" = 1 ] && { echo "$MSG"; return; }
	OUT=$(p1imodem raw $MSG)
	echo "$OUT"
	echo "$OUT" | grep -q "rx ch21: 00 0b 00 00 00 00 00 00 00 .* $HANDLE $STUB" && rm /run/ear-chan && return
	echo "no answer to the channel's release" >&2
	exit 1
}
. ./modem-line.sh
case $1 in
on|off)
	if [ "$DRY" != 1 ]; then
		trap line_give EXIT
		# HUP too (terminal closed): without it the shell ends and the service stays stopped
		trap 'exit 1' INT TERM HUP
		line_take || exit 1
	fi
	;;
esac
case $1 in
on)
	chan || exit 1
	# as on Symbian's wire: callback, 0, 0, direction ff fe, 0, 1, 4, f4
	openchan u32:0x$CB u16:0 u32:0 u8:255 u8:254 u8:0 u32:1 u32:4 u8:244
	;;
off)
	closechan
	;;
*)
	sed -n '2,5s/^# \{0,1\}//p' "$0"
	exit 1
	;;
esac
