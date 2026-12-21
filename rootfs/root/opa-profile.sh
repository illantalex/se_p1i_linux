#!/bin/sh
# opa-profile.sh A1 PATH [U8 U32] -- EXPERIMENT: load one of the modem's acoustic profiles
# (IAudioDevice method 21, as Symbian's M3SAudioDevMgr does; NOTES-modem-audio.md 6.1,
# 12.10), through opa.sh. Packed without padding:
#   u32 A1 (a modem-side object made at run time: its address differs between boots, and
#   a value from another boot's trace hung the modem once (NOTES-modem-audio.md 12.17);
#   take it from a trace in the same modem session),
#   u16 0, u32 0, u32 path length in characters with the NUL, UTF-16 path with the NUL,
#   u8 U8, u32 U32 (default 0 0, as the recording's load; the start-up load has 0 10000)
# Symbian's raw recording: opa-profile.sh 0x281398e8 /ifs/settings/acoustic/farfield_hq_rec.apf
# on the settings object (OBJ=<opa.txt address>, the second IAudioDevice). DRY=1 prints only.
[ $# -eq 2 ] || [ $# -eq 4 ] || { sed -n '2,10s/^# \{0,1\}//p' "$0"; exit 1; }
A1=$1
P=$2
ARGS="u32:$A1 u16:0 u32:0 u32:$((${#P} + 1))"
i=0
while [ $i -lt ${#P} ]; do
	c=$(printf %s "$P" | cut -c$((i + 1)))
	ARGS="$ARGS u16:$(printf %d "'$c")"
	i=$((i + 1))
done
ARGS="$ARGS u16:0 u8:${3:-0} u32:${4:-0}"
exec "$(dirname "$0")/opa.sh" "${OBJ:-IAudioDevice}" 21 $ARGS
