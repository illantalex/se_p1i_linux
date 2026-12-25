#!/bin/sh
# ear-path.sh on [PROFILE]|off|close -- sound from Linux in the earpiece: the modem's side as Symbian
# sets it for a VoIP call (NOTES-modem-audio.md 12.30): the profile (handset_call or
# handset_play, default handset_call), uplink and downlink mute off (methods 27 and 28, u8 0),
# method 34 (SetupMpPcm, u32 0, u8 1 = on), POWER_ON 1, method 35 (u8 1); then the driver's
# "Playback Route" Earpiece (the PCM device is 8 kHz mono then: play through plughw:0,0).
# off puts the route back first: without the modem's clock playback there stops.
# CHAN=1: for the modem's own sound (12.28) the downlink channel is opened too (method 19, with
# this boot's callback from other/opa_chan.txt); the DSP's sound stops while it is open.
# off closes the channel too (close: only that).
# ROUTE=0 leaves the route alone. DRY=1 prints the requests only.
cd "$(dirname "$0")" || exit 1
# one request; stop unless the modem answers it with status 0 (9, 0, this request's id)
req() {
	OUT=$("$@")
	echo "$OUT"
	[ "$DRY" = 1 ] && return
	ID=$(echo "$OUT" | sed -n 's/.* tx ch22: 00 08 00 00 00 .. .. .. .. \(.. .. .. ..\) .*/\1/p')
	[ -n "$ID" ] && echo "$OUT" | grep -q "rx ch22:.* 09 00 00 00 00 00 00 00 $ID" && return
	echo "no status 0 reply from the modem: stopping" >&2
	exit 1
}
LINE=$(./opa-apf.sh) || exit 1
OBJ=${LINE%% *}
export OBJ
# Method 34 goes to the audio manager's own IAudioDevice, not to a profile loader's: session
# 6a502ca8 in every trace and dump so far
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
# The driver's route: a playing or recording program must be closed first
route() { amixer -q -c0 cset name='Playback Route' "$1" || { echo "cannot set the route $1" >&2; return 1; }; }
ear_route() {
	[ "$DRY" = 1 ] || [ "$ROUTE" = 0 ] || [ "$CHAN" = 1 ] && return
	OLD=$(amixer -c0 cget name='Playback Route' | sed -n 's/^ *: values=//p')
	route Earpiece || exit 1
	[ "$OLD" = 2 ] || echo "$OLD" > /run/ear-route
}
old_route() {
	[ "$DRY" = 1 ] || [ ! -s /run/ear-route ] && return
	route "$(cat /run/ear-route)" || exit 1
	rm /run/ear-route
}
# p1ibat stopped around all the requests
. ./modem-line.sh
case $1 in
on|off|close)
	if [ "$DRY" != 1 ]; then
		trap line_give EXIT
		trap 'exit 1' INT TERM
		line_take || exit 1
	fi
	;;
esac
case $1 in
on)
	P=${2:-handset_call}
	case $P in handset_play|handset_call) ;; *) echo "profile: handset_play or handset_call" >&2; exit 1 ;; esac
	[ "$CHAN" != 1 ] || chan || exit 1
	req ./opa-profile.sh auto /ifs/settings/acoustic/$P.apf
	req ./opa.sh "$DEV" 27 u8:0
	req ./opa.sh "$DEV" 28 u8:0
	req ./opa.sh "$DEV" 34 u32:0 u8:1
	req ./opa-setting.sh POWER_ON 1
	req ./opa.sh "$DEV" 35 u8:1
	# as on Symbian's wire: callback, 0, 0, direction ff fe, 0, 1, 4, f4
	[ "$CHAN" != 1 ] || openchan u32:0x$CB u16:0 u32:0 u8:255 u8:254 u8:0 u32:1 u32:4 u8:244
	ear_route
	;;
close)
	closechan
	;;
off)
	old_route
	closechan
	req ./opa.sh "$DEV" 35 u8:0
	req ./opa-setting.sh POWER_ON 0
	req ./opa.sh "$DEV" 34 u32:0 u8:0
	;;
*)
	sed -n '2,13s/^# \{0,1\}//p' "$0"
	exit 1
	;;
esac
