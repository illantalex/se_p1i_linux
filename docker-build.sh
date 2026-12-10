#!/bin/sh
# docker-build.sh -- build the P1i Linux port in a container (docker/Dockerfile), so the PC
# only needs Docker. The checkout is mounted at /src and the outputs land in it as with the
# native scripts:
#
#   ./docker-build.sh [kernel]            build.sh: build/zImage-p1i (kernel, initramfs, tools)
#   ./docker-build.sh debian [SUITE]      mkdebian.sh: debian-armel-SUITE.tar.gz (privileged:
#                                         ARM emulation via the host's binfmt_misc, see
#                                         docker/binfmt.sh); SSH_PUBKEY=<file> as there
#   ./docker-build.sh payload HANDOVER    p1i_linux.bin in the handover project's baremetal/
#   ./docker-build.sh shell               a shell in the build environment
#
# Proprietary firmware (DSP, WLAN) is not part of the build: see README.
set -e

TOP=$(cd "$(dirname "$0")" && pwd)
IMAGE=${P1I_IMAGE:-p1i-build}
TTY=
[ -t 0 ] && [ -t 1 ] && TTY=-it

docker build -q -t "$IMAGE" "$TOP/docker" >/dev/null

# as the calling user, so the files in the checkout stay theirs
run() {
	docker run --rm $TTY -v "$TOP:/src" -w /src -u "$(id -u):$(id -g)" -e HOME=/tmp "$@"
}

case ${1:-kernel} in
kernel)
	run "$IMAGE" ./build.sh
	;;
debian)
	key=
	if [ -n "$SSH_PUBKEY" ]; then
		[ -r "$SSH_PUBKEY" ] || { echo "SSH_PUBKEY: $SSH_PUBKEY not readable" >&2; exit 1; }
		key="-v $(cd "$(dirname "$SSH_PUBKEY")" && pwd)/$(basename "$SSH_PUBKEY"):/tmp/key.pub:ro -e SSH_PUBKEY=/tmp/key.pub"
	fi
	# root and privileged: mmdebstrap builds a root file system, binfmt.sh may register
	# qemu-arm; the tarball is handed back to the calling user
	docker run --rm $TTY --privileged -v "$TOP:/src" -w /src $key "$IMAGE" sh -c \
		"binfmt.sh && ./mkdebian.sh ${2:-trixie} && chown $(id -u):$(id -g) debian-armel-${2:-trixie}.tar.gz"
	;;
payload)
	[ -d "$2/baremetal" ] || { echo "usage: $0 payload HANDOVER_DIR (with baremetal/)" >&2; exit 1; }
	H=$(cd "$2" && pwd)
	run -v "$H:/handover" "$IMAGE" payload.sh /handover
	;;
shell)
	run "$IMAGE" bash
	;;
*)
	sed -n '2,15p' "$0" >&2
	exit 1
	;;
esac
