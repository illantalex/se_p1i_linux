#!/bin/sh
# mic-loop.sh on|off -- EXPERIMENT: route the modem's microphone to the SoC's line in (what
# the ALSA capture records), as Symbian's raw recording does, without one having run
# (NOTES-modem-audio.md 12.10, 12.24). DRY=1 prints the requests only.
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
set_() { req ./opa-setting.sh "$1" "$2"; }
LINE=$(./opa-apf.sh) || exit 1
OBJ=${LINE%% *}
export OBJ
# p1ibat stopped around all the requests
. ./modem-line.sh
case $1 in
on|off)
	if [ "$DRY" != 1 ]; then
		trap line_give EXIT
		trap 'exit 1' INT TERM
		line_take || exit 1
	fi
	;;
esac
case $1 in
on)
	req ./opa-profile.sh auto /ifs/settings/acoustic/farfield_hq_rec.apf
	set_ POWER_ON 1
	set_ TXPGA1 4
	set_ RXPGA1 3
	set_ HIFI_ALOOP 1
	;;
off)
	set_ HIFI_ALOOP 0
	set_ POWER_ON 0
	;;
*)
	sed -n '2,4s/^# \{0,1\}//p' "$0"
	exit 1
	;;
esac
