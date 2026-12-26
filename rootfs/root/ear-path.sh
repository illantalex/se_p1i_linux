#!/bin/sh
# ear-path.sh on [PROFILE]|speaker|off -- the sound path for calls: the modem's side through the
# service (db2001modem earpiece on, NOTES-modem-audio.md 12.30), then the driver's "Playback
# Route" (the PCM device is 8 kHz mono then: play through plughw:0,0).
# on: Earpiece. PROFILE: handset_call, the default, or handset_play.
# speaker: Speakerphone, the rear speaker, with the profile farfield_call. "on" and "speaker"
#   also switch from one to the other while a call is running.
# off puts the route back first: without the modem's clock playback there stops.
# ROUTE=0 leaves the route alone.
cd "$(dirname "$0")" || exit 1
# The driver's route: a playing or recording program must be closed first
route() { amixer -q -c0 cset name='Playback Route' "$1" || { echo "cannot set the route $1" >&2; return 1; }; }
case $1 in
on|speaker)
	NAME=Earpiece PROFILE=${2:-handset_call}
	[ "$1" = on ] || NAME=Speakerphone PROFILE=farfield_call
	db2001modem earpiece on "$PROFILE" || exit 1
	[ "$ROUTE" = 0 ] && exit
	OLD=$(amixer -c0 cget name='Playback Route' | sed -n 's/^ *: values=//p')
	case $OLD in
	2|3)	# between the two: a failure leaves the call as it is
		route $NAME ;;
	*)	route $NAME || { db2001modem earpiece off; exit 1; }
		echo "$OLD" > /run/ear-route ;;
	esac
	;;
off)
	if [ -s /run/ear-route ]; then
		route "$(cat /run/ear-route)" || exit 1
		rm /run/ear-route
	fi
	[ ! -s /run/ear-chan ] || ./ear-chan.sh off || exit 1
	db2001modem earpiece off
	;;
*)
	sed -n '2,9s/^# \{0,1\}//p' "$0"
	exit 1
	;;
esac
