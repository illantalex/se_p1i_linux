#!/bin/sh
# ear-path.sh on [PROFILE]|off -- sound from Linux in the earpiece: the modem's side through the
# service (db2001modem earpiece on, NOTES-modem-audio.md 12.30; PROFILE: handset_call, the
# default, or handset_play), then the driver's "Playback Route" Earpiece (the PCM device is
# 8 kHz mono then: play through plughw:0,0).
# off puts the route back first: without the modem's clock playback there stops.
# ROUTE=0 leaves the route alone.
cd "$(dirname "$0")" || exit 1
# The driver's route: a playing or recording program must be closed first
route() { amixer -q -c0 cset name='Playback Route' "$1" || { echo "cannot set the route $1" >&2; return 1; }; }
case $1 in
on)
	db2001modem earpiece on ${2:+"$2"} || exit 1
	[ "$ROUTE" = 0 ] && exit
	OLD=$(amixer -c0 cget name='Playback Route' | sed -n 's/^ *: values=//p')
	route Earpiece || { db2001modem earpiece off; exit 1; }
	[ "$OLD" = 2 ] || echo "$OLD" > /run/ear-route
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
	sed -n '2,7s/^# \{0,1\}//p' "$0"
	exit 1
	;;
esac
