#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Development helper: put the freshly built plugin on a TV that already has the shared GStreamer
# registry overlay (/var/lib/webosbrew/gst-overlay.sh, from webos-dovi-l5fix), or take it off.
#   scripts/tv-dev.sh install TV_HOST     copy build/armv7/libgstearcpass.so and
#                                         libgstearctsdemux.so and apply
#   scripts/tv-dev.sh remove TV_HOST      drop it from the overlay
# Idle pre-started media pipelines are stopped so the next playback loads the new registry.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cmd=${1:?usage: tv-dev.sh install|remove TV_HOST}
host=${2:?usage: tv-dev.sh install|remove TV_HOST}
D=/media/developer/earcpass/plugins

if [ "$cmd" = install ]; then
	scp -q -o BatchMode=yes "$ROOT/build/armv7/libgstearcpass.so" \
		"$ROOT/build/armv7/libgstearctsdemux.so" "root@$host:/tmp/"
fi
ssh -o BatchMode=yes "root@$host" "set -eu
B=/var/lib/webosbrew
[ -f \$B/gst-overlay.sh ] || { echo 'no registry overlay on this TV' >&2; exit 1; }
if [ $cmd = install ]; then
	mkdir -p $D
	mv /tmp/libgstearcpass.so /tmp/libgstearctsdemux.so $D/
	grep -qx $D \$B/gst-overlay.dirs || echo $D >>\$B/gst-overlay.dirs
else
	sed -i '\#^$D\$#d' \$B/gst-overlay.dirs
fi
sh \$B/gst-overlay.sh remove >/dev/null
sh \$B/gst-overlay.sh install
for p in \$(pidof starfish-media-pipeline); do
	n=\$(for t in /proc/\$p/task/*; do cat \$t/comm 2>/dev/null; done | grep -vxE 'starfish-media-|tLibSystrim|tFragmentation' | wc -l)
	[ \$n -eq 0 ] && kill \$p && echo stopped idle pipeline \$p
done
true"
