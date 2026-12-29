#!/bin/sh
# ear-path.sh on [PROFILE]|speaker|headset|bluetooth|off -- the sound path for calls: the modem's side
# through the service (db2001modem earpiece on, NOTES-modem-audio.md 12.30), then the driver's
# "Playback Route" (the PCM device is 8 kHz mono then: play through plughw:0,0).
# on: Earpiece. PROFILE: handset_call, the default, or handset_play.
# speaker: Speakerphone, the rear speaker, with the profile farfield_call.
# headset: Headset, a wired headset and its microphone, with the profile phf_1_vid.
# bluetooth: Bluetooth, headphones that a call link (SCO) is open to, with the profile
#   bt_hbh_6xx_call; not from or to it while something records.
# on, speaker and headset also switch from one to another while a call is running.
# off puts the route back first: without the modem's clock playback there stops.
# ROUTE=0 leaves the route alone.
cd "$(dirname "$0")" || exit 1
# The driver's route: a playing or recording program must be closed first. A short sound, such as a
# message's, is waited for (3 s)
route() {
	for i in 1 2 3 4 5 6; do
		amixer -q -c0 cset name='Playback Route' "$1" 2>/dev/null && return
		sleep 0.5
	done
	amixer -q -c0 cset name='Playback Route' "$1" || { echo "cannot set the route $1" >&2; return 1; }
}
case $1 in
on|speaker|headset|bluetooth)
	case $1 in
	on) NAME=Earpiece PROFILE=${2:-handset_call} ;;
	speaker) NAME=Speakerphone PROFILE=farfield_call ;;
	headset) NAME=Headset PROFILE=phf_1_vid ;;
	bluetooth) NAME=Bluetooth PROFILE=bt_hbh_6xx_call ;;
	esac
	db2001modem earpiece on "$PROFILE" || exit 1
	[ "$ROUTE" = 0 ] && exit
	OLD=$(amixer -c0 cget name='Playback Route' | sed -n 's/^ *: values=//p')
	case $OLD in
	2|3|4|5)	# between these: a failure leaves the call as it is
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
	sed -n '2,12s/^# \{0,1\}//p' "$0"
	exit 1
	;;
esac
