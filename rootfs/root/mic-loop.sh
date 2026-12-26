#!/bin/sh
# mic-loop.sh on|off -- the modem's microphone to the SoC's line in (what the ALSA capture
# records), as Symbian's raw recording does (NOTES-modem-audio.md 12.10, 12.24), through the
# modem service.
case $1 in
on|off) exec db2001modem microphone "$1" ;;
esac
sed -n '2,4s/^# \{0,1\}//p' "$0"
exit 1
