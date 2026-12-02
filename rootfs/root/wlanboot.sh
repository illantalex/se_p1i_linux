#!/bin/sh
# wlanboot.sh [MAC] -- (MAC default: the WLAN address of phone 2, as Symbian uses it) EXPERIMENT (WLAN stages 2, 3): power the Philips BGW200 up and boot its
# firmware with bgwtool, as WifiPhilipsSa2443Spi.pdd does: boot.bin (register 0x0d = 4 starts
# it, register 0x11 -> 0x26), firmware.bin in 32 KB blocks (register 0x11 -> 0x42), register
# 5 = 1, then register 15 nonzero = firmware running; then RunFirmware (firmware ready = event
# 5) and the Init message with the MAC address. The images (Z:\resource\PhgSA2443_*.bin) are
# expected in /root/wlan. Afterwards e.g. "bgwtool scan 1" (active) or "bgwtool scan 0 120 150"
# (passive, 120-150 ms per channel); one command at a time.
#
# The SPI1 pins are switched to SPI before power-up and stay so: the module counts every
# clock edge and never resynchronises, so a pin switch while it is powered shifts the stream
# until the next power cycle.
cd "$(dirname "$0")"
T=./bgwtool
W=${WLAN_FW:-/root/wlan}
$T off; sleep 0.5
$T raw 0 >/dev/null 2>&1		# SPI1 set up (pins as SPI) with the module off
$T on; sleep 0.3
[ "$($T rreg 0)" = "reg 0x00 = 0x00f0" ] || { echo "no answer from the module"; $T regs; exit 1; }
$T bulk $W/PhgSA2443_boot.bin || exit 1
$T wreg 0x0d 4
$T wait 0x11 0x26 2000 | grep -q ok || { echo "boot.bin did not start"; $T regs; exit 1; }
$T fw $W/PhgSA2443_firmware.bin || exit 1
$T wait 0x11 0x42 2000 | grep -q ok || { echo "firmware.bin not taken"; $T regs; exit 1; }
$T wreg 5 1
$T wait 15 1 2000 | grep -q ok || { echo "firmware did not start"; $T regs; exit 1; }
$T run 500 | grep -q "event 5" || { echo "no firmware ready event"; $T regs; exit 1; }
$T init ${1:-00:1d:28:c3:d0:d0} 1000 | grep -q "transmit done" || { echo "Init not taken"; exit 1; }
echo "BGW200 firmware running, Init sent"
