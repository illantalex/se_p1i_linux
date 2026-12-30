#!/bin/sh
# mbx2d.sh -- on the phone: run mbx2d (from /tmp) with the card unmounted, swap off and the root
# read-only, so that a hang costs nothing; everything comes back afterwards.
#   sh mbx2d.sh [mmu|rect|full|copy|screen]...	(default: mmu rect full copy)
B=/usr/local/bin/busybox; C=0x40004094; P=/tmp/mbx2d
trap '$B devmem $C 32 0; echo "clock off: $($B devmem $C)"; mount -o remount,rw /
grep -q " /media/card " /proc/mounts || mount /media/card
swapon /swapfile; grep -E " (/|/media/card) " /proc/mounts | cut -d" " -f2-3; tail -n +2 /proc/swaps' EXIT
sync
swapoff /swapfile || { echo "STOP: swap stays on"; exit 1; }
umount /media/card || { echo "STOP: card busy"; exit 1; }
mount -o remount,ro / || { echo "STOP: / busy"; exit 1; }
sync; echo "card unmounted, / read-only"
for m in ${*:-mmu rect full copy}; do
	echo "== $m"; timeout 30 $P $m || { echo "stopped at $m ($?)"; exit 1; }
done
