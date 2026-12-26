# modem-line.sh -- sourced by the scripts that send to the modem past the driver, for experiments
# (opa.sh, ear-chan.sh; p1imodem works on the UART's registers). The modem service db2001modem uses
# the same line; two frames at the same time or too close together hang the modem until Symbian is
# started again (NOTES-modem-audio.md 12.33). So: the service really gone, then a pause; for
# several requests in a row stop it once around all of them.
line_take() {
	HELD=
	[ -n "$(pidof db2001modem)" ] || return 0
	HELD=1
	db2001modem stop	# it first finishes what it is doing
	i=0
	while [ -n "$(pidof db2001modem)" ]; do
		i=$((i + 1))
		[ $i -le 120 ] || { echo "db2001modem does not stop: nothing sent to the modem" >&2; HELD=; return 1; }
		sleep 0.1
	done
	sleep 0.5
}
line_give() {
	[ -z "$HELD" ] || db2001modem -d
	HELD=
}
