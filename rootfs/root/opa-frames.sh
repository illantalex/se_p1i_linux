#!/bin/sh
# opa-frames.sh -- the frames for "p1imodem calls" from requests on stdin, one per line:
#   ADDR METHOD [ARG...]
# ADDR: opa.txt's first column. ARG: u32:N, u16:N, u8:N (decimal or 0x hex) or str:TEXT (u32
# length in characters with the NUL, UTF-16 text with the NUL). The same bytes as opa.sh,
# opa-setting.sh and opa-profile.sh send, without a process per value (6 s for ear-path.sh on).
# Request ids are left 0: p1imodem sets them. FORCE=1 as for opa.sh.
exec 3<&0
M=$(awk '$1 == "/dev/mspblk0p1" { print $2; exit }' /proc/mounts)
[ -n "$M" ] || { echo "the card is not mounted" >&2; exit 1; }
# Another Symbian boot's addresses hang the modem (opa.sh)
BOOT=$(($(date +%s) - $(cut -d. -f1 /proc/uptime)))
AGE=$((BOOT - $(stat -c %Y "$M/other/opa.txt"))) || exit 1
if [ "$FORCE" != 1 ] && { [ $AGE -gt 1800 ] || [ $AGE -lt -60 ]; }; then
	echo "other/opa.txt is not from the Symbian boot before this handover ($AGE s before it;" >&2
	echo "FORCE=1 to use it anyway)" >&2
	exit 1
fi
tr -d "\r" < "$M/other/opa.txt" | awk '
function num(s,   i, v) {
	if (s ~ /^[0-9]+$/) return s + 0
	if (s !~ /^0x[0-9a-fA-F]+$/) { bad = 1; return 0 }
	s = tolower(s)
	for (i = 3; i <= length(s); i++) v = v * 16 + index("0123456789abcdef", substr(s, i, 1)) - 1
	return v
}
function le(v, n,   s) {
	for (; n > 0; n--) { s = s sprintf(" %02x", v % 256); v = int(v / 256) }
	return s
}
BEGIN { for (i = 32; i < 127; i++) ord[sprintf("%c", i)] = i }
FNR == NR { ses[$1] = $3; stub[$1] = $4; next }
NF {
	bad = 0
	if (!($1 in ses)) bad = 1
	f = "16 00" le(8, 4) le(num("0x" ses[$1]), 4) le(0, 4) le(num("0x" stub[$1]), 4) le(0, 4) le(num($2), 4)
	for (i = 3; i <= NF; i++) {
		t = substr($i, 1, index($i, ":") - 1); a = substr($i, index($i, ":") + 1)
		if (t == "u32") f = f le(num(a), 4)
		else if (t == "u16") f = f le(num(a), 2)
		else if (t == "u8") f = f le(num(a), 1)
		else if (t == "str") {
			f = f le(length(a) + 1, 4)
			for (j = 1; j <= length(a); j++) f = f le(ord[substr(a, j, 1)], 2)
			f = f le(0, 2)
		} else bad = 1
	}
	if (bad) { print "bad request: " $0 > "/dev/stderr"; exit 1 }
	print f
}' - /dev/fd/3
