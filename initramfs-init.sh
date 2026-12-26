#!/bin/sh
# /init of the P1i initramfs (build.sh installs it as rootfs/init).
#
# If the Memory Stick has a Linux root on partition 2 (Debian, see mkdebian.sh), switch to
# it; otherwise, or if other/noroot exists on the card's FAT partition, run the BusyBox
# system of this initramfs as before (/sbin/init = BusyBox init, /etc/inittab, rcS).

ROOT=/dev/mspblk0p2

mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev

fallback() {
	echo "p1i-init: $1, staying in the initramfs"
	umount /newroot 2>/dev/null
	umount /proc /sys /dev 2>/dev/null
	exec /sbin/init
}

# The card is detected and read about 1.3 s after boot: wait up to 3 s for it, then up to
# 2 s more for its partitions.
i=0
while [ ! -b /dev/mspblk0 ] && [ $i -lt 30 ]; do usleep 100000; i=$((i + 1)); done
[ -b /dev/mspblk0 ] || fallback "no Memory Stick"
i=0
while [ ! -b $ROOT ] && [ $i -lt 20 ]; do usleep 100000; i=$((i + 1)); done

# The firmware the handover app copies from Symbian's ROM to the card's other/firmware/
# (audio DSP, WLAN) goes into /lib/firmware, for this initramfs and (below) the Linux root.
if mount -o ro /dev/mspblk0p1 /mnt 2>/dev/null; then
	[ -d /mnt/other/firmware ] && mkdir -p /lib/firmware && cp -r /mnt/other/firmware/. /lib/firmware/
	noroot=$([ -e /mnt/other/noroot ] && echo 1)
	umount /mnt
fi
[ -b $ROOT ] || fallback "no partition 2 on the Memory Stick"
[ -n "$noroot" ] && fallback "other/noroot on the card"

mount -o rw,noatime $ROOT /newroot || fallback "cannot mount $ROOT"
[ -e /newroot/sbin/init ] || fallback "no /sbin/init on $ROOT"

# Keep the root's copy of our tools (memdump, evdump, p1ikbd, dsptool, uartspy, p1ibat,
# p1imodem, db2001modem, gpio*) and the firmware from this payload and the card current.
if ! cmp -s /usr/bin/gpiod-multi /newroot/usr/local/bin/gpiod-multi; then
	mkdir -p /newroot/usr/local/bin
	cp /usr/bin/gpiod-multi /newroot/usr/local/bin/
	for t in /usr/bin/*; do
		[ "$(readlink $t)" = gpiod-multi ] && ln -sfn gpiod-multi /newroot/usr/local/bin/${t##*/}
	done
fi
# BusyBox too, for applets Debian lacks (devmem).
cmp -s /bin/busybox /newroot/usr/local/bin/busybox || cp /bin/busybox /newroot/usr/local/bin/
[ -d /lib/firmware ] && mkdir -p /newroot/lib/firmware && cp -a /lib/firmware/. /newroot/lib/firmware/

# Random seed: the ARM926 has no cycle counter for the kernel's jitter entropy, so the pool
# only counted as initialised after ~90 s of interrupts, and sshd's getrandom() held up the
# boot (and the gettys behind it). seedrng credits the seed saved on the card at the last
# boot and stores a fresh one; the very first boot still waits.
mkdir -p /newroot/var/lib/seedrng
seedrng -d /newroot/var/lib/seedrng
# A seed saved before the pool is initialised is "no-credit" and is not credited at the
# next boot either, so it never gets out of that: once the pool is ready (reading
# /dev/random blocks until then), save a creditable seed for the next boot. Runs inside the
# new root, so it survives switch_root.
# (/dev is moved into the new root only below: wait for it first.)
chroot /newroot /usr/local/bin/busybox sh -c "B=/usr/local/bin/busybox
	while [ ! -c /dev/random ]; do \$B sleep 1; done
	\$B head -c 1 /dev/random >/dev/null && \$B seedrng -d /var/lib/seedrng" \
	</dev/null >/dev/null 2>&1 &

# The modem service: battery level, low battery warnings, poweroff when empty, power key, LEDs,
# earpiece. The modem's radio goes off (flight mode: Linux has no use for the network yet;
# "db2001modem radio on").
# It runs inside the new root (its poweroff and /run), so it waits there for /dev, which
# is moved in below.
chroot /newroot /usr/local/bin/busybox sh -c "B=/usr/local/bin/busybox
	while [ ! -c /dev/mem ]; do \$B sleep 1; done
	exec /usr/local/bin/db2001modem -d -r off" </dev/null >/dev/null 2>&1 &

# Hardware watchdog: a hang (even with interrupts off) resets the phone into Symbian after
# 60 s instead of leaving it dead until the battery comes out. Fed every 15 s; its clock
# stops with the SoC's in STOP mode, so long sleeps are fine. Inside the new root, like
# db2001modem (killed cleanly at shutdown, which disarms it).
chroot /newroot /usr/local/bin/busybox sh -c "B=/usr/local/bin/busybox
	while [ ! -c /dev/watchdog ]; do \$B sleep 1; done
	exec \$B watchdog -F -T 60 -t 15 /dev/watchdog" </dev/null >/dev/null 2>&1 &

# USB network to the PC: address, route, DNS, clock (see /etc/p1i-usbnet.sh).
/etc/p1i-usbnet.sh /newroot

# The keypad daemon, inside the new root like db2001modem: it opens the console in front by its
# path on each switch (fbshell and other programs on their own console), which from the
# initramfs root would no longer exist after switch_root. Typing works from the first getty
# on.
chroot /newroot /usr/local/bin/busybox sh -c "B=/usr/local/bin/busybox
	while [ ! -c /dev/tty0 ]; do \$B sleep 1; done
	exec /usr/local/bin/p1ikbd" </dev/null >/dev/null 2>&1 &

# Debian checks the root while it is still read-only, then remounts it read-write.
mount -o remount,ro /newroot
echo "p1i-init: switching to $ROOT, $(cut -d' ' -f1 /proc/uptime)s after boot"
umount /proc /sys
mount --move /dev /newroot/dev
exec switch_root /newroot /sbin/init
