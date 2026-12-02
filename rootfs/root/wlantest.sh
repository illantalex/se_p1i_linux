#!/bin/sh
# wlantest.sh [keep] -- EXPERIMENT (WLAN stage 1): power the Philips BGW200 up and look for
# signs of life, the way Symbian's drivers start it (WifiPhilipsSa2443Spi.pdd, spiextension.dll):
#   - WLAN_POW = STMPE801 line 3 on (GPIODRIVER export #134); the PDD then waits for the chip;
#   - WLAN_IRQ = GPI_04 (P3_INP_STATE bit 4) watched for 2 s;
#   - SPI1 (0x20088000) set up as spiextension does (SPI_CTRL clock + pins, block reset, CON:
#     unidirectional, mode 3, threshold, 8 bits, master) but slow (RATE 0x7f, ~400 kHz), then
#     16 bytes received with WLAN_CS# (GPO_02) low.
# Power goes off again at the end unless "keep" is given.
B=busybox
SPI=0x20088000
r() { $B devmem $1 ${2:-32}; }
w() { $B devmem $1 ${3:-32} $2; }
gpi4() { echo $(( ($(r 0x40028000) >> 4) & 1 )); }
up() { awk '{print $1}' /proc/uptime; }

echo "before: WLAN_IRQ=$(gpi4) GPO=$(r 0x4002800C) SPI_CTRL=$(r 0x400040C4)"

echo "== power on (WLAN_POW)"
killall gpioset 2>/dev/null
gpioset -z -c gpiochip0 3=1
t0=$(up); last=x
while [ $(awk -v a=$t0 -v b=$(up) 'BEGIN{print (b-a<2)}') = 1 ]; do
	v=$(gpi4)
	[ "$v" != "$last" ] && echo "  +$(awk -v a=$t0 -v b=$(up) 'BEGIN{printf "%.2f", b-a}') s WLAN_IRQ=$v" && last=$v
done

echo "== SPI1 receive, 16 bytes"
w 0x400040C4 0x3			# SPI1 clock on, pins as SPI
w $SPI 1 8; w $SPI 3 8; w $SPI 1 8	# GLOBAL: enable, block reset pulse
CON=$(( 0x800000 | 0x30000 | 0x4000 | (7 << 9) | 0x80 | 0x7f ))
w $((SPI + 4)) $CON			# RXTX = 0: receive
w 0x40028004 0x4; w 0x40028008 0x4	# WLAN_CS# high, then low
w $((SPI + 8)) 16			# FRM: 16 frames
bytes=""
i=0
while [ $i -lt 16 ]; do
	n=0
	while [ $(( $(r $((SPI + 0x10)) 16) & 1 )) = 1 ] && [ $n -lt 200 ]; do n=$((n + 1)); done
	bytes="$bytes $(printf %02x $(( $(r $((SPI + 0x14)) 16) & 0xff )))"
	i=$((i + 1))
done
w 0x40028004 0x4			# WLAN_CS# high
echo "  data:$bytes"
echo "  STAT=$(r $((SPI + 0x10))) CON=$(r $((SPI + 4))) FRM=$(r $((SPI + 8))) WLAN_IRQ=$(gpi4)"
w 0x400040C4 0x0			# SPI1 clock and pins off again

if [ "$1" != keep ]; then
	killall gpioset 2>/dev/null
	gpioset -z -c gpiochip0 3=0; sleep 0.2; killall gpioset 2>/dev/null
	echo "== power off: WLAN_IRQ=$(gpi4)"
fi
