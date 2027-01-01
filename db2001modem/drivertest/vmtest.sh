#!/bin/sh
# vmtest.sh OPA_TXT OPA_APF_TXT [WORK_DIR] -- the kernel driver db2001-modem.c, as it is in linux/,
# and the service on top of it, in virtual machines on the PC with a simulated UART and modem
# (simmodem.c). Needs QEMU for x86_64 with KVM, Docker with the image of docker-build.sh, and a
# static busybox. The test kernel is built in WORK_DIR (default /tmp/db2001-vmtest; about 5 minutes
# the first time). DRIVER=FILE tests another version of the driver.
# The two files are the ones linuxhandover writes; they stay out of the repository.
set -e
[ -f "$2" ] || { sed -n '2,7s/^# \{0,1\}//p' "$0"; exit 1; }
OPA=$(readlink -f "$1"); APF=$(readlink -f "$2"); W=${3:-/tmp/db2001-vmtest}
HERE=$(dirname "$(readlink -f "$0")"); TOP=$(readlink -f "$HERE/../..")
mkdir -p "$W/build" "$W/mod"; W=$(readlink -f "$W")

cp "$HERE/vm.config" "$W/"
cp "$HERE/simmodem.c" "$W/mod/"
cp "$TOP/linux/drivers/power/supply/user_battery.c" "$W/mod/"
cp "${DRIVER:-$TOP/linux/drivers/misc/db2001-modem.c}" "$W/mod/driver.c"
cat > "$W/mod/Kbuild" <<'K'
obj-m := simmodem.o user_battery.o
ccflags-y := -DDRIVER=\"driver.c\"
K
cat > "$W/build.sh" <<'B'
set -e
M="make -C /src/linux O=/work/build ARCH=x86_64"
$M KCONFIG_ALLCONFIG=/work/vm.config allnoconfig
$M -j$(($(nproc) - 2)) bzImage modules_prepare
make -C /work/build ARCH=x86_64 M=/work/mod modules
gcc -O2 -Wall -static -o /work/drivertest /src/db2001modem/drivertest/drivertest.c
gcc -O2 -Wall -static -o /work/db2001modem /src/db2001modem/*.c
B
docker build -q -t p1i-vmtest "$HERE" > /dev/null
docker run --rm -v "$TOP:/src:ro" -v "$W:/work" -u "$(id -u):$(id -g)" -e HOME=/tmp p1i-vmtest \
	sh /work/build.sh > "$W/build.log" 2>&1 || { tail -30 "$W/build.log"; exit 1; }

run() {
	R=$W/root-$1
	mkdir -p "$R/bin" "$R/proc" "$R/sys" "$R/dev" "$R/run" "$R/tmp" "$R/media/card/other"
	cp "$(command -v busybox)" "$W/drivertest" "$W/db2001modem" "$R/bin/"
	cp "$HERE/init.sh" "$R/init"; chmod 755 "$R/init"
	cp "$W/mod/simmodem.ko" "$W/mod/user_battery.ko" "$R/"
	cp "$OPA" "$R/media/card/other/opa.txt"; cp "$APF" "$R/media/card/other/opa_apf.txt"
	(cd "$R" && find . | cpio -o -H newc -R 0:0 2>/dev/null | gzip -1) > "$W/$1.cpio.gz"
	# one processor, as the phone
	timeout 100 qemu-system-x86_64 -enable-kvm -cpu host -smp 1 -m 256 -nographic -no-reboot \
		-net none -kernel "$W/build/arch/x86/boot/bzImage" -initrd "$W/$1.cpio.gz" \
		-append "console=ttyS0 loglevel=4 panic=-1 test=$1" 2>&1 < /dev/null | tr -d '\r' > "$W/$1.log"
}
for t in driver random service battery; do run $t & done
wait
for t in driver random service battery; do
	sed -n '/^\[.*simmodem\|^  \|^[a-z]*$\|^[0-9]* FAILED\|^all ok/p' "$W/$t.log"
	grep "^$t: " "$W/$t.log" || echo "$t: DID NOT FINISH, see $W/$t.log"
done
[ "$(cat "$W/driver.log" "$W/random.log" "$W/service.log" "$W/battery.log" | grep -c ": PASSED$")" = 4 ]
