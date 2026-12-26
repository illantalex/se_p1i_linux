# modem-line.sh -- sourced by the scripts that send to the modem themselves, for experiments
# (opa.sh, ear-chan.sh). The modem service db2001modem, or p1ibat before it, uses the same line;
# two frames at the same time or too close together hang the modem until Symbian is started again
# (NOTES-modem-audio.md 12.33). So: whichever runs really gone, then a pause; for several
# requests in a row stop it once around all of them.
line_take() {
	HOLDER=
	for p in db2001modem p1ibat; do
		[ -n "$(pidof $p)" ] || continue
		HOLDER=$p
		# the service first finishes what it is doing
		if [ $p = db2001modem ]; then db2001modem stop; else kill $(pidof $p); fi
		i=0
		while [ -n "$(pidof $p)" ]; do
			i=$((i + 1))
			[ $i -le 120 ] || { echo "$p does not stop: nothing sent to the modem" >&2; HOLDER=; return 1; }
			sleep 0.1
		done
		sleep 0.5
	done
}
line_give() {
	case $HOLDER in
	db2001modem) db2001modem -d ;;
	# in a session of its own at once: with "ssh -t" the end of the script right after this
	# otherwise kills it before it has detached itself (no battery level or power key then)
	p1ibat) setsid -w p1ibat ;;
	esac
	HOLDER=
}
