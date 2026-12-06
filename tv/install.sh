#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Install earcpass on a rooted LG webOS TV. Run as root from the unpacked release directory:
#   sh install.sh
# Copies the plugin to /media/developer/earcpass, adds its directory to the shared GStreamer
# registry overlay (the same overlay webos-dovi-l5fix uses), applies it now and installs the
# overlay's boot hook. Nothing is written to system partitions; uninstall.sh undoes it.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
D=/media/developer/earcpass
B=/var/lib/webosbrew

[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
[ -f "$HERE/libgstearcpass.so" ] || { echo "missing libgstearcpass.so next to install.sh" >&2; exit 1; }

mkdir -p "$D/plugins" "$B/init.d"
cp "$HERE/libgstearcpass.so" "$D/plugins/libgstearcpass.so.tmp"
mv "$D/plugins/libgstearcpass.so.tmp" "$D/plugins/libgstearcpass.so"
[ -f "$D/earcpass.conf" ] || cp "$HERE/earcpass.conf" "$D/earcpass.conf"
cp "$HERE/gst-overlay.sh" "$B/gst-overlay.sh"
grep -qx "$D/plugins" "$B/gst-overlay.dirs" 2>/dev/null || echo "$D/plugins" >>"$B/gst-overlay.dirs"
cp "$HERE/gst-overlay-boot" "$B/init.d/30-gst-overlay"
chmod 755 "$B/init.d/30-gst-overlay"

sh "$B/gst-overlay.sh" remove >/dev/null
sh "$B/gst-overlay.sh" install
# LG pre-starts media pipelines, which read the registry once: stop the idle ones
for p in $(pidof starfish-media-pipeline); do
	n=$(for t in /proc/$p/task/*; do cat "$t/comm" 2>/dev/null; done | grep -vxE 'starfish-media-|tLibSystrim|tFragmentation' | wc -l)
	[ "$n" -eq 0 ] && kill "$p" && echo "stopped idle pipeline $p"
done
echo "done: start a new playback (log: /tmp/earcpass.log, settings: $D/earcpass.conf)"
