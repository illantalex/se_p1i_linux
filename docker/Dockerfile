# Build environment for the Sony Ericsson P1i Linux port (see README, "Building with Docker"):
# the kernel with its initramfs and tools (build.sh), the Debian root (mkdebian.sh) and the
# handover's bare-metal payload. Debian trixie, as on the phone; ./docker-build.sh uses it.
FROM debian:trixie

RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
	# kernel (arm-none-eabi) and the armel glibc user space (BusyBox, libgpiod, own tools)
	gcc-arm-none-eabi binutils-arm-none-eabi \
	gcc-arm-linux-gnueabi libc6-dev-armel-cross \
	# kernel build tools (libssl-dev: cfg80211's compiled-in regulatory certificates)
	build-essential bc bison flex libssl-dev cpio kmod python3 perl rsync file \
	# downloads and the kernel tree (build.sh applies patches/ with git am)
	curl ca-certificates xz-utils bzip2 git \
	# Debian root: mmdebstrap with ARM emulation for the packages' scripts
	mmdebstrap qemu-user qemu-user-binfmt debian-archive-keyring arch-test \
	&& rm -rf /var/lib/apt/lists/*

# build.sh runs as the calling user (files in the checkout stay theirs): any user may use
# git in the mounted checkout, whatever uid owns it
RUN git config --system --add safe.directory '*'

COPY binfmt.sh payload.sh /usr/local/bin/
WORKDIR /src
