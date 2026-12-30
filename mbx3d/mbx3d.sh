#!/bin/sh
# mbx3d.sh -- on the phone: run mbx3d (from /tmp) with the card unmounted, swap off and the root
# read-only, so that a hang costs nothing; everything comes back afterwards.
#   sh mbx3d.sh start|clear|flat|tri|turn|screen|tex|persp|cross|cube|spin ...
# With `screen` and `spin` it first waits up to 5 minutes for the display to be on.
B=/usr/local/bin/busybox; C=0x40004094; P=/tmp/mbx3d
K=/sys/class/graphics/fbcon/cursor_blink	# the text console draws its cursor under the shell
case " $* " in *" screen "*|*" spin "*)
	n=0
	while [ "$(cat /sys/class/backlight/backlight/bl_power)" != 0 ]; do
		n=$((n + 1)); [ $n -gt 300 ] && { echo "the display stays off"; exit 1; }
		sleep 1
	done;;
esac
trap 'echo 1 > $K; $B devmem $C 32 0; echo "clock off: $($B devmem $C)"; mount -o remount,rw /
grep -q " /media/card " /proc/mounts || mount /media/card
swapon /swapfile; grep -E " (/|/media/card) " /proc/mounts | cut -d" " -f2-3; tail -n +2 /proc/swaps' EXIT
trap 'exit 130' INT TERM HUP
sync
swapoff /swapfile || { echo "STOP: swap stays on"; exit 1; }
umount /media/card || { echo "STOP: card busy"; exit 1; }
mount -o remount,ro / || { echo "STOP: / busy"; exit 1; }
echo 0 > $K
sync; echo "card unmounted, / read-only"
for m in ${*:-start}; do
	echo "== $m"; timeout 60 $P $m -o /tmp/mbx3d-$m.raw || { echo "stopped at $m ($?)"; exit 1; }
done
