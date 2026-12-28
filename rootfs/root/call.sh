#!/bin/sh
# call.sh [-s|-H] PEER_ADDRESS [VOLUME] [p1icall options...] -- a test call with a PC through the
# earpiece and the microphone (p1icall.c): sets the earpiece up (ear-path.sh, about 2 s), calls
# until Ctrl-C (over ssh: ssh -t) or for -d SECONDS, then puts the route and the volume back.
# -s: the loudspeaker instead (default volume 4). -H: a wired headset (default volume 4, over
# Wi-Fi: it takes the USB socket). ear-path.sh on|speaker|headset switches during the call.
# A headset plugged in or out during the call switches to it and back by itself.
# NOT ENCRYPTED: over USB, or a Wi-Fi network of your own.
# VOLUME: "Playback Volume" meanwhile, default 8 (4 to 12 are comfortable at the ear; Symbian's
# calls are near 18). On the PC, with headphones: p1icall-pc -a pulse 192.168.7.2
MODE=on VOL=8
case $1 in
-s) MODE=speaker VOL=4; shift ;;
-H) MODE=headset VOL=4; shift ;;
esac
case $1 in
[0-9]*) PEER=$1; shift ;;
*) sed -n '2,10s/^# \{0,1\}//p' "$0"; exit 1 ;;
esac
case $1 in [0-9]*) VOL=$1; shift ;; esac
D=$(cd "$(dirname "$0")" && pwd)
OLD=$(amixer -c0 cget name='Playback Volume' | sed -n 's/^ *: values=//p')
vol() { amixer -q -c0 cset name='Playback Volume' "$1"; }
# in a session of its own: Ctrl-C or a closed terminal must not end it halfway
ear() { setsid -w "$D/ear-path.sh" "$1" > "/tmp/call-$1.log" 2>&1 < /dev/null; }
vol "$VOL"
if ! ear $MODE; then
	echo "the earpiece setup failed:" >&2
	tail -n 3 /tmp/call-$MODE.log | cut -c1-100 >&2
	vol "$OLD"
	exit 1
fi
# Ctrl-C ends p1icall; the rest still has to run
trap : INT TERM HUP
# Real-time priority: its 30 ms of sound in reserve run out while another program starts, such as
# the player of a message's sound
chrt -f 10 p1icall -a alsa "$@" "$PEER" &
CALL=$!
# Plugged in: the headset, out: what the call began with (after -H: the earpiece). Only a
# change counts, as the service does not know what was plugged in before it started
acc() { sed -n 's/^accessory=//p' /run/p1i-battery; }
# With the volumes of a call begun that way
HVOL=4 BACK=$MODE BVOL=$VOL
[ $MODE != headset ] || { HVOL=$VOL BACK=on BVOL=8; }
(
	trap 'exit 0' TERM
	LAST=$(acc)
	while sleep 1; do
		A=$(acc)
		[ "$A" != "$LAST" ] && [ -n "$A" ] || continue
		LAST=$A
		case $A in
		headset) vol "$HVOL"; ear headset ;;
		none) ear $BACK && vol "$BVOL" ;;
		esac || echo "the switch failed: accessory $A" >&2
	done
) &
WATCH=$!
wait $CALL
R=$?
kill -TERM $CALL 2>/dev/null
wait $CALL 2>/dev/null
# a switch that has begun ends first
kill -TERM $WATCH 2>/dev/null
wait $WATCH 2>/dev/null
vol "$OLD"
ear off || { echo "the earpiece did not switch off cleanly: /tmp/call-off.log" >&2; exit 1; }
# 128 and more: only the signal that ended the wait
[ $R -ge 128 ] || exit $R
