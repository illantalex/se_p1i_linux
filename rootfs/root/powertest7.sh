#!/bin/sh
# powertest7.sh -- EXPERIMENT: what does Wi-Fi cost in standby, with and without power save?
# Runs detached (pull the USB cable within DELAY s), backlight off, STOP on. wlan0 must be
# associated (wpa_supplicant running). Phases of PHASE s, ROUNDS times:
#   down (wlan0 down: module off) -> active (associated, power save off) -> ps (power save on)
# The modem's current reading follows the load within about a minute: compare the second
# half of each phase. At the end wlan0 is up with power save as found, STOP and the backlight
# as found.
# Log: /media/card/other/powertest7.log
#
#   ./powertest7.sh [DELAY_S] [PHASE_S] [ROUNDS]   (defaults 60, 420, 2)

DELAY=${1:-60}
PHASE=${2:-420}
ROUNDS=${3:-2}
LOG=/media/card/other/powertest7.log
BL=/sys/class/backlight/backlight/brightness
P=/sys/module/pnx4008_idle/parameters

if [ "$POWERTEST_BG" != 1 ]; then
	POWERTEST_BG=1 setsid "$0" "$@" </dev/null >/dev/null 2>&1 &
	echo "running detached; pull the USB cable within $DELAY s; log: $LOG"
	exit 0
fi

bat() { grep "^$1=" /run/p1i-battery | cut -d= -f2; }
wifi() { wpa_cli -i wlan0 status 2>/dev/null | grep '^wpa_state=' | cut -d= -f2; }
sample() {
	echo "$(date +%T) $1 cur=$(bat battery_current) mv=$(bat battery_mv)" \
	     "pct=$(bat battery_percent) wifi=$(wifi) stops=$(cat $P/stops)" >> $LOG
	sync
}
phase() {	# NAME
	case $1 in
	down)	ip link set wlan0 down ;;
	active|ps)
		ip link show wlan0 | grep -q ',UP' || ip link set wlan0 up
		[ $1 = ps ] && iw dev wlan0 set power_save on || iw dev wlan0 set power_save off
		# associated again after a down phase (wpa_supplicant reconnects by itself)
		t=0
		while [ "$(wifi)" != COMPLETED ] && [ $t -lt 60 ]; do sleep 1; t=$((t + 1)); done
		;;
	esac
	end=$(( $(date +%s) + PHASE ))
	while [ $(date +%s) -lt $end ]; do
		sample "$1"
		sleep 30
	done
}

old=$(cat $BL)
oldstop=$(cat $P/stop)
oldps=$(iw dev wlan0 get power_save | cut -d' ' -f3)
echo "start $(date) delay=$DELAY phase=$PHASE rounds=$ROUNDS (power save was $oldps)" >> $LOG
sleep "$DELAY"
echo 0 > $BL
echo 1 > $P/stop
i=0
while [ $i -lt "$ROUNDS" ]; do
	phase down
	phase active
	phase ps
	i=$((i + 1))
done
iw dev wlan0 set power_save "$oldps"
[ "$oldstop" = Y ] || echo 0 > $P/stop
echo "$old" > $BL
sample end
echo "done $(date)" >> $LOG
sync
