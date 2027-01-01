#!/bin/busybox sh
# /init of the virtual machine (vmtest.sh): test=driver, random, service or battery on the command line
/bin/busybox --install -s /bin
export PATH=/bin
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev; mount -t tmpfs run /run
for a in $(cat /proc/cmdline); do case $a in test=*) T=${a#test=} ;; esac; done
insmod /simmodem.ko || echo "FAIL: no simmodem.ko"
insmod /user_battery.ko || echo "FAIL: no user_battery.ko"
P=/sys/module/simmodem/parameters
B=/sys/class/power_supply/battery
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
	check "the kernel's battery" "$(cat $B/capacity $B/status | tr '\n' ' ')" "80 Discharging "
	echo 16000c000000040000000900000003000000""2d00000000 > $P/notify; sleep 1
	check "the kernel's battery after it" "$(cat $B/capacity)" 45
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
	check "battery again after the crash" "$(cat $B/capacity)" 80
	db2001modem stop; R=$?; sleep 0.1; check "stop" "$R $(pidof db2001modem)" "0 "
	check "no battery without the service" "$(ls /sys/class/power_supply)" ""
	db2001modem -d; db2001modem stop; db2001modem -d; check "started right after a stop" $? 0; db2001modem stop
	db2001modem -d; echo 1 > $P/deaf; sleep 4
	R=$(db2001modem radio on 2>&1); check "does not wake up" "$R" "db2001modem: error the modem does not wake up (no CTS): nothing sent"
	echo 0 > $P/deaf; db2001modem stop; db2001modem -d; sleep 2
	check "works after a restart" "$(db2001modem radio on)" "radio on"
	check "rules kept, bytes lost" "$(cat $P/violations) $(cat $P/lost)" "0 0"
	;;
battery)
	D=/dev/user-battery
	check "no battery yet" "$(ls /sys/class/power_supply)" ""
	exec 3> $D
	check "nothing known" "$(cat $B/capacity 2>&1)" "cat: read error: No data available"
	check "type" "$(cat $B/type)" Battery
	check "a second program" "$( (exec 4> $D) 2>&1 | grep -c busy)" 1
	all() { (cd $B; cat status capacity voltage_now current_now charge_now 2>/dev/null) | tr '\n' ' '; }
	good="status=Not charging\ncapacity=66\nvoltage_now=4004000\ncurrent_now=-16600\ncharge_now=749000\n"
	printf "$good" >&3; check "all values" "$? $(all)" "0 Not charging 66 4004000 -16600 749000 "
	for bad in "capacity=101" "capacity=-1" "capacity=" "capacity=5x" "capacity" "=5" "volt=5" "status=Flying" \
		"status=" "capacity=5\ncapacity=6" "capacity=5\nvolt=5" "capacity=99999999999" "capacity=7\0x" \
		"capacity=8$(printf '%250s' | tr ' ' '\\' | sed 's/\\/\\n/g')"; do
		printf "$bad" >&3 2>/dev/null; R=$?
		check "refused: $(echo "$bad" | cut -c1-24)" "$R $(all)" "1 Not charging 66 4004000 -16600 749000 "
	done
	printf "capacity=12" >&3; check "the others are not known any more" "$(all)" "12 "
	printf "\n" >&3; check "nothing known again" "$(all)" ""
	for s in Unknown Charging Discharging "Not charging" Full; do
		printf "status=$s\n" >&3; check "$s" "$(cat $B/status)" "$s"
	done
	# readers while it changes, comes and goes
	(for i in $(seq 300); do cat $B/uevent $B/capacity; done > /dev/null 2>&1) 3>&- &
	(while [ -d /proc/$! ]; do cat /sys/class/power_supply/*/status; done > /dev/null 2>&1) 3>&- &
	for i in $(seq 200); do printf "capacity=$((i % 100))\n" >&3; done
	exec 3>&-
	for i in $(seq 100); do printf "capacity=$i\nstatus=Full\n" > $D || FAILED=1; done
	sleep 2
	check "gone" "$(ls /sys/class/power_supply)" ""
	rmmod user_battery; check "unload" $? 0
	;;
random) drivertest random || FAILED=1 ;;
*) drivertest || FAILED=1 ;;
esac
# lockdep, sleeping in the wrong place, use after free... (RETBleed: the PC's processor)
dmesg | grep -v RETBleed | grep -i "RULE\|lost\|warn\|bug:\|deadlock\|suspicious\|sleeping function\|call trace\|hung\|ODEBUG" && FAILED=1
echo "$T: $([ $FAILED = 0 ] && echo PASSED || echo FAILED)"
poweroff -f
