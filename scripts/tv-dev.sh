#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Development helper: put fresh builds on a TV that already has the shared GStreamer registry
# overlay (/var/lib/webosbrew/gst-overlay.sh, from webos-dovi-l5fix), or take them off.
#   scripts/tv-dev.sh install TV_HOST     build/armv7/libgstearcpass.so and the copies of LG's
#                                         components (build/armv7/lg/), bound over LG's, and apply
#   scripts/tv-dev.sh remove TV_HOST      LG's components back, earcpass out of the overlay
# Idle pre-started media pipelines are stopped so the next playback loads the new registry.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cmd=${1:?usage: tv-dev.sh install|remove TV_HOST}
host=${2:?usage: tv-dev.sh install|remove TV_HOST}
D=/media/developer/earcpass

if [ "$cmd" = install ]; then
	ssh -o BatchMode=yes "root@$host" "rm -rf /tmp/earcpass-dev && mkdir -p /tmp/earcpass-dev/lg/lib /tmp/earcpass-dev/lg/res"
	scp -q -o BatchMode=yes "$ROOT/build/armv7/libgstearcpass.so" "$ROOT/tv/lg-plugins.sh" \
		"$ROOT/tv/earcpass-boot" "root@$host:/tmp/earcpass-dev/"
	scp -q -o BatchMode=yes "$ROOT"/build/armv7/lg/*.so "$ROOT"/build/armv7/lg/stock.sha256 "root@$host:/tmp/earcpass-dev/lg/"
	scp -q -o BatchMode=yes "$ROOT"/build/armv7/lg/lib/* "root@$host:/tmp/earcpass-dev/lg/lib/"
	scp -q -o BatchMode=yes "$ROOT"/build/armv7/lg/res/* "root@$host:/tmp/earcpass-dev/lg/res/"
fi
ssh -o BatchMode=yes "root@$host" "set -eu
B=/var/lib/webosbrew
[ -f \$B/gst-overlay.sh ] || { echo 'no registry overlay on this TV' >&2; exit 1; }
if [ -f $D/lg-plugins.sh ]; then sh $D/lg-plugins.sh unbind; fi
if [ $cmd = install ]; then
	rm -rf $D/lg
	mkdir -p $D/plugins $D/lg/lib $D/lg/res
	mv /tmp/earcpass-dev/libgstearcpass.so $D/plugins/
	mv /tmp/earcpass-dev/lg/*.so /tmp/earcpass-dev/lg/stock.sha256 $D/lg/
	mv /tmp/earcpass-dev/lg/lib/* $D/lg/lib/
	mv /tmp/earcpass-dev/lg/res/* $D/lg/res/
	mv /tmp/earcpass-dev/lg-plugins.sh $D/
	cp /tmp/earcpass-dev/earcpass-boot \$B/init.d/20-earcpass && chmod 755 \$B/init.d/20-earcpass
	rm -rf /tmp/earcpass-dev
	grep -qx $D/plugins \$B/gst-overlay.dirs || echo $D/plugins >>\$B/gst-overlay.dirs
	sh $D/lg-plugins.sh bind
else
	rm -f \$B/init.d/20-earcpass
	sed -i '\#^$D/plugins\$#d' \$B/gst-overlay.dirs
fi
sh \$B/gst-overlay.sh remove >/dev/null
sh \$B/gst-overlay.sh install
for p in \$(pidof starfish-media-pipeline); do
	n=\$(for t in /proc/\$p/task/*; do cat \$t/comm 2>/dev/null; done | grep -vxE 'starfish-media-|tLibSystrim|tFragmentation' | wc -l)
	[ \$n -eq 0 ] && kill \$p && echo stopped idle pipeline \$p
done
true"
