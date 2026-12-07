#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Install webos-earc-passthrough on a rooted LG webOS TV. Run as root from the unpacked release
# directory:
#   sh install.sh
# Copies the earcpass plugin to /media/developer/earcpass and adds its directory to the shared
# GStreamer registry overlay (the same overlay webos-dovi-l5fix uses); copies the patched copies of
# LG's demuxer plugins (lg/: MP4, TS/M2TS, AVI, VOB/MPG, built from LG's webOS 26 source with DTS
# and TrueHD handed over) and bind-mounts them over LG's; installs the boot hooks and applies it
# all now. Nothing is written to system partitions; uninstall.sh undoes it.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
D=/media/developer/earcpass
B=/var/lib/webosbrew
LG="libgstisomp4.so libgstmpegtsdemux.so libgstavi.so libgstmpegpsdemux.so"

[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
for f in libgstearcpass.so lg-demuxers.sh earcpass-boot gst-overlay.sh gst-overlay-boot; do
	[ -f "$HERE/$f" ] || { echo "missing $f next to install.sh" >&2; exit 1; }
done
for f in $LG; do
	[ -f "$HERE/lg/$f" ] || { echo "missing lg/$f next to install.sh" >&2; exit 1; }
done

# Each copy of LG's plugins must load on this TV before it replaces LG's.
[ -e /usr/lib/libsystrim.so.3 ] && export LD_PRELOAD=/usr/lib/libsystrim.so.3
for f in $LG; do
	GST_REGISTRY_1_0=/tmp/earcpass-check.bin GST_REGISTRY_UPDATE=yes gst-inspect-1.0 "$HERE/lg/$f" 2>&1 \
		| grep -q "Plugin Details" || { rm -f /tmp/earcpass-check.bin; echo "lg/$f does not load on this TV; nothing installed" >&2; exit 1; }
done
rm -f /tmp/earcpass-check.bin

[ -f "$D/lg-demuxers.sh" ] && sh "$D/lg-demuxers.sh" unbind
mkdir -p "$D/plugins" "$D/lg" "$B/init.d"
cp "$HERE/libgstearcpass.so" "$D/plugins/libgstearcpass.so.tmp"
mv "$D/plugins/libgstearcpass.so.tmp" "$D/plugins/libgstearcpass.so"
rm -f "$D/plugins/libgstearctsdemux.so"   # a separate file in development builds
for f in $LG; do
	cp "$HERE/lg/$f" "$D/lg/$f.tmp"
	mv "$D/lg/$f.tmp" "$D/lg/$f"
done
cp "$HERE/lg-demuxers.sh" "$D/lg-demuxers.sh"
[ -f "$D/earcpass.conf" ] || cp "$HERE/earcpass.conf" "$D/earcpass.conf"
cp "$HERE/earcpass-boot" "$B/init.d/20-earcpass"
chmod 755 "$B/init.d/20-earcpass"
cp "$HERE/gst-overlay.sh" "$B/gst-overlay.sh"
grep -qx "$D/plugins" "$B/gst-overlay.dirs" 2>/dev/null || echo "$D/plugins" >>"$B/gst-overlay.dirs"
cp "$HERE/gst-overlay-boot" "$B/init.d/30-gst-overlay"
chmod 755 "$B/init.d/30-gst-overlay"

sh "$D/lg-demuxers.sh" bind
sh "$B/gst-overlay.sh" remove >/dev/null
if ! sh "$B/gst-overlay.sh" install; then
	sh "$D/lg-demuxers.sh" unbind
	sh "$B/gst-overlay.sh" install || true
	echo "the registry overlay failed with LG's demuxers replaced; they are back to LG's" >&2
	exit 1
fi
# LG pre-starts media pipelines, which read the registry once: stop the idle ones
for p in $(pidof starfish-media-pipeline); do
	n=$(for t in /proc/$p/task/*; do cat "$t/comm" 2>/dev/null; done | grep -vxE 'starfish-media-|tLibSystrim|tFragmentation' | wc -l)
	[ "$n" -eq 0 ] && kill "$p" && echo "stopped idle pipeline $p"
done
echo "done: start a new playback (log: /tmp/earcpass.log, settings: $D/earcpass.conf)"
