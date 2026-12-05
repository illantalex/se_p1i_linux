#!/bin/sh
# wpaloop.sh BSSID SSID [TRIES]: WLAN boot, scan for the channel, then "bgwtool wpa" (WPA2-PSK,
# passphrase in BGW_PSK) until the join gets as far as the handshake. WPA_SECS = how long
# "bgwtool wpa" listens (default 25).
cd /root
i=0
while [ $i -lt ${3:-5} ]; do
	i=$((i + 1))
	./wlanboot.sh >/dev/null 2>&1 || { echo boot failed; exit 1; }
	ch=
	for s in 1 2 3 4; do
		ch=$(BGW_QUIET=1 ./bgwtool scan 1 50 150 | grep -i "^$1" | awk '{print $3}' | head -1)
		[ -n "$ch" ] && break
	done
	[ -n "$ch" ] || { echo "try $i: $1 not found in 4 scans"; continue; }
	echo "== try $i, channel $ch"
	./bgwtool wpa "$1" "$ch" "$2" ${WPA_SECS:-25} > /tmp/wpa.log 2>&1
	grep -q "join failed" /tmp/wpa.log && { echo "join failed"; continue; }
	grep -v "^$" /tmp/wpa.log
	break
done
