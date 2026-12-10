#!/bin/sh
# binfmt.sh -- make sure the host kernel runs ARM binaries through qemu (needed by
# mmdebstrap for an armel root). binfmt_misc is global to the host: a handler that is
# already registered is used as it is; otherwise this image's qemu-arm entry is registered
# as Debian ships it, with the F flag (the kernel opens the static interpreter at once, so
# it also works after the container is gone, until the host reboots). Needs a privileged
# container.
set -e
B=/proc/sys/fs/binfmt_misc
[ -e $B/register ] || mount -t binfmt_misc binfmt_misc $B
if [ -e $B/qemu-arm ]; then
	echo "binfmt: qemu-arm already registered on the host"
	exit 0
fi
conf=$(ls /usr/lib/binfmt.d/qemu-arm.conf 2>/dev/null) ||
	{ echo "binfmt: qemu-arm.conf missing in the image" >&2; exit 1; }
case $(sed 's/.*://' "$conf") in
*F*) ;;
*) echo "binfmt: $conf has no F flag" >&2; exit 1 ;;
esac
cat "$conf" > $B/register
echo "binfmt: registered qemu-arm ($(sed -n 2p $B/qemu-arm))"
