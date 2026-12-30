#!/bin/sh
# mbx3d.sh -- on the phone: run mbx3d (from /tmp) with the card unmounted, swap off and the root
# read-only, so that a hang costs nothing; everything comes back afterwards.
#   sh mbx3d.sh start|clear|flat|tri ...
B=/usr/local/bin/busybox; C=0x40004094; P=/tmp/mbx3d
trap '$B devmem $C 32 0; echo "clock off: $($B devmem $C)"; mount -o remount,rw /
grep -q " /media/card " /proc/mounts || mount /media/card
swapon /swapfile; grep -E " (/|/media/card) " /proc/mounts | cut -d" " -f2-3; tail -n +2 /proc/swaps' EXIT
sync
swapoff /swapfile || { echo "STOP: swap stays on"; exit 1; }
umount /media/card || { echo "STOP: card busy"; exit 1; }
mount -o remount,ro / || { echo "STOP: / busy"; exit 1; }
sync; echo "card unmounted, / read-only"
for m in ${*:-start}; do
	echo "== $m"; timeout 30 $P $m -o /tmp/mbx3d-$m.raw || { echo "stopped at $m ($?)"; exit 1; }
done
