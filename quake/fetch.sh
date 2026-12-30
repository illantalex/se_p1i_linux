#!/bin/sh
# fetch.sh -- TyrQuake's source (GPL, https://disenchant.net/tyrquake) in the version this port was made
# with, into build/tyrquake. The GitHub copy has the same commits and is faster to fetch.
set -e
COMMIT=e3a16759eed90016d7e39cae1be266aa4ff6251b
URL=${TYRQUAKE_URL:-https://github.com/sezero/tyrquake.git}
cd "$(dirname "$0")"
[ -d build/tyrquake/.git ] || git init -q build/tyrquake
git -C build/tyrquake fetch -q --depth 1 "$URL" "$COMMIT"
git -C build/tyrquake -c advice.detachedHead=false checkout -q -f "$COMMIT"
git -C build/tyrquake apply "$PWD/tyrquake.patch"	# two faults of TyrQuake itself
echo "build/tyrquake: $(git -C build/tyrquake log -1 --format='%h %s')"
