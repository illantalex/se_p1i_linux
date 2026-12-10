#!/bin/sh
# Build a minimal Debian armel root file system for the P1i as a tarball, to be unpacked
# onto the Memory Stick's Linux partition (see README). Runs on the PC, as root:
#
#   sudo ./mkdebian.sh [SUITE]          (default: trixie) -> debian-armel-SUITE.tar.gz
#
# or without any of the tools below on the PC: ./docker-build.sh debian (see README).
#
# Needs mmdebstrap and qemu user-mode emulation for ARM registered with binfmt_misc
# (Debian/Ubuntu: apt install mmdebstrap qemu-user-binfmt, or qemu-user-static on older
# releases), so that the packages' scripts run here and nothing is left for the phone. On
# non-Debian hosts (Ubuntu) also debian-archive-keyring, for the Debian signing keys.
#
# The result boots with sysvinit (systemd is too heavy for 208 MHz / 128 MB) and gives root
# shells without a password on the display (tty1) and the serial console (ttyS0). SSH logs
# in as root by key only: SSH_PUBKEY=<file> puts that public key into root's
# authorized_keys. Packages: the base system, SSH, kexec-tools (kexec-deploy.sh), audio
# (ALSA, mpg123, xmp, openmpt123), Wi-Fi (wpa_supplicant, iw), USB and modem tools (lsusb,
# picocom), htop, v4l-utils. A 128 MB swap file is included.
set -e

SUITE=${1:-trixie}
OUT=debian-armel-$SUITE.tar.gz
PACKAGES=sysvinit-core,debian-archive-keyring,e2fsprogs,dosfstools,procps,iproute2,nano,less,ncurses-term,psmisc
PACKAGES=$PACKAGES,openssh-server,kexec-tools,alsa-utils,mpg123,xmp,openmpt123,wpasupplicant,iw
PACKAGES=$PACKAGES,usbutils,picocom,htop,v4l-utils

[ "$(id -u)" = 0 ] || { echo "run as root (sudo)"; exit 1; }
command -v mmdebstrap >/dev/null || { echo "mmdebstrap is not installed"; exit 1; }
[ -e /proc/sys/fs/binfmt_misc/qemu-arm ] ||
	{ echo "no qemu-arm binfmt handler (install qemu-user-binfmt)"; exit 1; }

KEYRING=/usr/share/keyrings/debian-archive-keyring.gpg
[ -e $KEYRING ] || { echo "$KEYRING missing (install debian-archive-keyring)"; exit 1; }
[ -z "$SSH_PUBKEY" ] || [ -r "$SSH_PUBKEY" ] || { echo "SSH_PUBKEY: $SSH_PUBKEY not readable"; exit 1; }
export SSH_PUBKEY	# for the customize hook

mmdebstrap --arch=armel --variant=minbase --include=$PACKAGES --keyring=$KEYRING \
	--customize-hook='chroot "$1" passwd -d root' \
	--customize-hook='echo p1i > "$1/etc/hostname"' \
	--customize-hook='printf "127.0.0.1\tlocalhost\n127.0.1.1\tp1i\n" > "$1/etc/hosts"' \
	--customize-hook='mkdir -p "$1/media/card"' \
	--customize-hook='rm -f "$1/etc/resolv.conf" && printf "nameserver 9.9.9.9\nnameserver 1.1.1.1\n" > "$1/etc/resolv.conf"' \
	--customize-hook='cat > "$1/etc/fstab" <<EOF
# <device>        <mount point> <type> <options>                         <dump> <pass>
/dev/mspblk0p2    /             ext4   defaults,noatime                  0      1
/dev/mspblk0p1    /media/card   vfat   noatime,nofail,utf8,shortname=mixed 0    0
tmpfs             /tmp          tmpfs  defaults,nosuid,nodev             0      0
/swapfile         none          swap   sw                                0      0
EOF' \
	--customize-hook='dd if=/dev/zero of="$1/swapfile" bs=1M count=128 status=none &&
		chmod 600 "$1/swapfile" && mkswap "$1/swapfile" >/dev/null' \
	--customize-hook='f="$1/etc/default/kexec"; sed -i "/^LOAD_KEXEC=/d" "$f" &&
		echo "LOAD_KEXEC=false	# a reboot goes back to Symbian" >> "$f"' \
	--customize-hook='[ -z "$SSH_PUBKEY" ] || { mkdir -p -m 700 "$1/root/.ssh" &&
		install -m 600 "$SSH_PUBKEY" "$1/root/.ssh/authorized_keys"; }' \
	--customize-hook='sed -i -e "/^[1-6]:/d" -e "/^#T0/d" "$1/etc/inittab" &&
		printf "%s\n" \
		"1:2345:respawn:/sbin/agetty --autologin root --noclear tty1 linux" \
		"T0:2345:respawn:/sbin/agetty --autologin root -L 115200 ttyS0 vt100" \
		>> "$1/etc/inittab"' \
	--customize-hook='echo "export PATH=/usr/local/bin:\$PATH" > "$1/etc/profile.d/p1i.sh"' \
	--customize-hook="sync-in $(dirname "$0")/debian-overlay /" \
	--customize-hook='chown -R root:root "$1/etc/boot.d" "$1/usr/local/sbin" "$1/usr/local/share/p1i"' \
	"$SUITE" "$OUT"

echo "Done: $OUT ($(du -h "$OUT" | cut -f1))"
