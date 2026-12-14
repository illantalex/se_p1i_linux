#!/bin/sh
# opa-setting.sh NAME VALUE -- EXPERIMENT: set one of the modem's named audio settings
# (IAudioDevice method 22, as Symbian's M3SAudioDevMgr does: POWER_ON, HIFI_ALOOP, TXPGA1,
# RXPGA1), through opa.sh. Layout from the P1i OpaClient.dll proxy (NOTES-modem-audio.md 6.2),
# packed without padding:
#   u32 name length in characters with the NUL, UTF-16 name with the NUL,
#   u32 1, u16 VALUE (a one-element descriptor), u32 1 (trailing, meaning unknown)
# HIFI_ALOOP 1 = 36 bytes: 0b 00 00 00, "HIFI_ALOOP\0", 01 00 00 00, 01 00, 01 00 00 00, as in
# Symbian's trace (rom_dump/mic/opa_watch_mictest.txt). DRY=1 prints the frame only;
# OBJ=<opa.txt address> picks one of the IAudioDevice objects (default: the first).
[ $# -eq 2 ] || { sed -n '2,10s/^# \{0,1\}//p' "$0"; exit 1; }
NAME=$1
VALUE=$2
ARGS="u32:$((${#NAME} + 1))"
i=0
while [ $i -lt ${#NAME} ]; do
	c=$(printf %s "$NAME" | cut -c$((i + 1)))
	ARGS="$ARGS u16:$(printf %d "'$c")"
	i=$((i + 1))
done
ARGS="$ARGS u16:0 u32:1 u16:$VALUE u32:1"
exec "$(dirname "$0")/opa.sh" "${OBJ:-IAudioDevice}" 22 $ARGS
