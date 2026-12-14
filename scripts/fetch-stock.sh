#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Record the SHA-256 of each of LG's files that the copies in build/armv7/lg replace, as the TV they
# are built for has them, into build/armv7/lg/stock.sha256: tv/lg-plugins.sh binds the copies only
# over files that match it (a firmware update or another TV keeps LG's own). Reads LG's files under
# any bind mount (in a private mount namespace on the TV), so a TV with the plugin installed works.
# Run on the host after scripts/build-lg-plugins.sh:
#   scripts/fetch-stock.sh root@TV_IP
set -eu
HOST=${1:?usage: fetch-stock.sh root@TV_IP}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LG=$ROOT/build/armv7/lg
RES=/usr/palm/resources/com.webos.resource.media-framework.resource/lib/gstreamer-1.0
[ -d "$LG" ] || { echo "no $LG: run scripts/build-lg-plugins.sh" >&2; exit 1; }
# the same copy -> target mapping as tv/lg-plugins.sh
targets=$(
	for f in "$LG"/*.so; do [ -f "$f" ] && echo "/usr/lib/gstreamer-1.0/$(basename "$f")"; done
	for f in "$LG"/lib/*; do [ -f "$f" ] && echo "/usr/lib/$(basename "$f")"; done
	for f in "$LG"/res/*; do [ -f "$f" ] && echo "$RES/$(basename "$f")"; done
)
ssh -o BatchMode=yes "$HOST" "unshare -m --propagation private sh -c 'for t in \"\$@\"; do umount \"\$t\" 2>/dev/null; done; sha256sum \"\$@\"' sh $(echo $targets)" </dev/null >"$LG/stock.sha256.tmp"
n=$(echo "$targets" | wc -l)
[ "$(wc -l <"$LG/stock.sha256.tmp")" -eq "$n" ] || { echo "expected $n hashes:" >&2; cat "$LG/stock.sha256.tmp" >&2; exit 1; }
mv "$LG/stock.sha256.tmp" "$LG/stock.sha256"
cat "$LG/stock.sha256"
