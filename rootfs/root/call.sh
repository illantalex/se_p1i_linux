#!/bin/sh
# call.sh [-s] PEER_ADDRESS [VOLUME] [p1icall options...] -- a test call with a PC through the
# earpiece and the microphone (p1icall.c): sets the earpiece up (ear-path.sh, about 2 s), calls
# until Ctrl-C (over ssh: ssh -t) or for -d SECONDS, then puts the route and the volume back.
# -s: the loudspeaker instead (default volume 4). ear-path.sh on|speaker switches during the call.
# NOT ENCRYPTED: over USB only.
# VOLUME: "Playback Volume" meanwhile, default 8 (4 to 12 are comfortable at the ear; Symbian's
# calls are near 18). On the PC, with headphones: p1icall-pc -a pulse 192.168.7.2
MODE=on VOL=8
[ "$1" != -s ] || { MODE=speaker VOL=4; shift; }
case $1 in
[0-9]*) PEER=$1; shift ;;
*) sed -n '2,8s/^# \{0,1\}//p' "$0"; exit 1 ;;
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
p1icall -a alsa "$@" "$PEER" &
CALL=$!
wait $CALL
R=$?
kill -TERM $CALL 2>/dev/null
wait $CALL 2>/dev/null
vol "$OLD"
ear off || { echo "the earpiece did not switch off cleanly: /tmp/call-off.log" >&2; exit 1; }
# 128 and more: only the signal that ended the wait
[ $R -ge 128 ] || exit $R
