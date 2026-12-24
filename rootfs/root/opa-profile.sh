#!/bin/sh
# opa-profile.sh auto|A1 PATH [U8 U32] -- EXPERIMENT: load one of the modem's acoustic profiles
# (IAudioDevice method 21, as Symbian's M3SAudioDevMgr does; NOTES-modem-audio.md 6.1,
# 12.10, 12.24), through opa.sh. Packed without padding:
#   u32 A1 (the modem's address for the caller's ICBAudioDevice callback; it differs between
#   boots, and another boot's value hung the modem (12.17). "auto" takes this boot's from
#   other/opa_apf.txt, which linuxhandover writes with opa.txt before every handover),
#   u16 0, u32 0, u32 path length in characters with the NUL, UTF-16 path with the NUL,
#   u8 U8, u32 U32 (default 0 0, as the recording's load; the start-up load has 0 10000)
# Symbian's raw recording: opa-profile.sh auto /ifs/settings/acoustic/farfield_hq_rec.apf
# "auto" also picks the object: the audio server's IAudioDevice, whose last method was 22
# (a setting); OBJ=<opa.txt address> picks another loader's. DRY=1 prints only.
[ $# -eq 2 ] || [ $# -eq 4 ] || { sed -n '2,13s/^# \{0,1\}//p' "$0"; exit 1; }
A1=$1
P=$2
if [ "$A1" = auto ]; then
	LINE=$("$(dirname "$0")/opa-apf.sh" $OBJ) || exit 1
	OBJ=${LINE%% *}
	A1=0x${LINE##* }
	echo "object $OBJ, callback $A1"
fi
ARGS="u32:$A1 u16:0 u32:0 u32:$((${#P} + 1))"
i=0
while [ $i -lt ${#P} ]; do
	c=$(printf %s "$P" | cut -c$((i + 1)))
	ARGS="$ARGS u16:$(printf %d "'$c")"
	i=$((i + 1))
done
ARGS="$ARGS u16:0 u8:${3:-0} u32:${4:-0}"
exec "$(dirname "$0")/opa.sh" "${OBJ:-IAudioDevice}" 21 $ARGS
