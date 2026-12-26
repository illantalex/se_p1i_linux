#!/bin/busybox sh
# /init of the virtual machine (vmtest.sh): test=driver, random or service on the command line
/bin/busybox --install -s /bin
export PATH=/bin
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev; mount -t tmpfs run /run
for a in $(cat /proc/cmdline); do case $a in test=*) T=${a#test=} ;; esac; done
insmod /simmodem.ko || echo "FAIL: no simmodem.ko"
P=/sys/module/simmodem/parameters
FAILED=0
check() {
	if [ "$2" = "$3" ]; then echo "  ok   $1"; else echo "  FAIL $1: \"$2\", not \"$3\""; FAILED=1; fi
}
case $T in
service)
	# opa.txt of a scan 10 minutes before this boot
	touch -d "@$(($(date +%s) - 600))" /media/card/other/opa.txt
	touch -d "@$(($(date +%s) - 580))" /media/card/other/opa_apf.txt
	db2001modem -d -r off; check "start" $? 0
	sleep 3
	check "status" "$(db2001modem status | grep "level\|radio\|modem=" | tr '\n' ' ')" "level=80 radio=off modem=ok "
	echo 16000c000000040000000900000003000000""2d00000000 > $P/notify; sleep 1
	check "notification" "$(head -n 1 /run/p1i-battery)" "level=45"
	for i in 1 2 3; do
		db2001modem earpiece on > /tmp/on; check "earpiece on" "$? $(grep -c done /tmp/on)" "0 6"
		echo 16000c000000040000000900000003000000""2c00000000 > $P/notify
		db2001modem earpiece off > /tmp/off; check "earpiece off" "$? $(grep -c done /tmp/off)" "0 3"
	done
	db2001modem microphone on > /dev/null; check "microphone" $? 0
	# the worker, before a client is there too: the newest process
	worker() { pidof db2001modem | tr ' ' '\n' | sort -n | tail -n 1; }
	W=$(worker)
	db2001modem earpiece on > /tmp/on & sleep 0.5; kill -9 $W; wait $!
	sleep 7
	check "a new worker" "$([ "$(worker)" != $W ] && echo yes)" yes
	check "started again after a crash in the middle" "$(db2001modem earpiece on | grep -c done)" 6
	check "another profile" "$(db2001modem earpiece on farfield_call | grep -c done)" 6
	db2001modem stop; R=$?; sleep 0.1; check "stop" "$R $(pidof db2001modem)" "0 "
	db2001modem -d; db2001modem stop; db2001modem -d; check "started right after a stop" $? 0; db2001modem stop
	db2001modem -d; echo 1 > $P/deaf; sleep 4
	R=$(db2001modem radio on 2>&1); check "does not wake up" "$R" "db2001modem: error the modem does not wake up (no CTS): nothing sent"
	echo 0 > $P/deaf; db2001modem stop; db2001modem -d; sleep 2
	check "works after a restart" "$(db2001modem radio on)" "radio on"
	check "rules kept, bytes lost" "$(cat $P/violations) $(cat $P/lost)" "0 0"
	;;
random) drivertest random || FAILED=1 ;;
*) drivertest || FAILED=1 ;;
esac
# lockdep, sleeping in the wrong place, use after free... (RETBleed: the PC's processor)
dmesg | grep -v RETBleed | grep -i "RULE\|lost\|warn\|bug:\|deadlock\|suspicious\|sleeping function\|call trace\|hung\|ODEBUG" && FAILED=1
echo "$T: $([ $FAILED = 0 ] && echo PASSED || echo FAILED)"
poweroff -f
