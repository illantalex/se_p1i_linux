# modem-line.sh -- sourced by the scripts that send to the modem themselves (opa.sh, ear-path.sh,
# mic-loop.sh). p1ibat uses the same line and sends for up to a second after its start; two
# frames at the same time or too close together hang the modem until Symbian is started again
# (NOTES-modem-audio.md 12.33). So: p1ibat really gone, then a pause; for several requests in
# a row stop it once around all of them.
line_take() {
	BAT=$(pidof p1ibat)
	[ -n "$BAT" ] || return 0
	kill $BAT
	i=0
	while [ -n "$(pidof p1ibat)" ]; do
		i=$((i + 1))
		[ $i -le 50 ] || { echo "p1ibat does not stop: nothing sent to the modem" >&2; BAT=; return 1; }
		sleep 0.1
	done
	sleep 0.5
}
line_give() {
	if [ -n "$BAT" ]; then p1ibat; fi
	BAT=
}
