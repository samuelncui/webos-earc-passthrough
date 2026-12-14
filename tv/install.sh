#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Install webos-earc-passthrough on a rooted LG webOS TV. Run as root from the unpacked release
# directory:
#   sh install.sh
# Copies the earcpass plugin to /media/developer/earcpass and adds its directory to the shared
# GStreamer registry overlay (the same overlay webos-dovi-l5fix uses); copies the copies of LG's
# GStreamer components (lg/: the MP4, TS/M2TS, AVI, VOB/MPG and WAV demuxers, the typefinders, the
# audio parsers; lg/lib/: the RIFF library; lg/res/: the HLS/DASH demuxers; built from LG's webOS 26
# source with LG's DTS switch on) and bind-mounts them over LG's; installs the boot hooks and
# applies it all now. Nothing is written to system partitions; uninstall.sh undoes it.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
D=/media/developer/earcpass
B=/var/lib/webosbrew
LG="libgstisomp4.so libgstmpegtsdemux.so libgstavi.so libgstmpegpsdemux.so libgstwavparse.so
	libgsttypefindfunctions.so libgstaudioparsers.so"
LIBS="lib/libgstriff-1.0.so.0.2410.0"
RES="res/libgstadaptiveng.so"

[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
for f in libgstearcpass.so lg-plugins.sh earcpass-boot gst-overlay.sh gst-overlay-boot; do
	[ -f "$HERE/$f" ] || { echo "missing $f next to install.sh" >&2; exit 1; }
done
for f in $LG $LIBS $RES stock.sha256; do
	[ -f "$HERE/lg/$f" ] || { echo "missing lg/$f next to install.sh" >&2; exit 1; }
done
# the copies are for one firmware: LG's files on this TV must be the ones they were built against
if ! EARCPASS_LG="$HERE/lg" sh "$HERE/lg-plugins.sh" verify; then
	echo "this release is for another firmware or TV (see above); nothing installed: build it for this TV" >&2
	exit 1
fi

# The plugin and each copy must load on this TV before they replace LG's: the copies with the copied
# RIFF library in front of LG's (the AVI demuxer uses it).
[ -e /usr/lib/libsystrim.so.3 ] && export LD_PRELOAD=/usr/lib/libsystrim.so.3
C=/tmp/earcpass-check
rm -rf "$C" && mkdir -p "$C"
for l in $LIBS; do ln -s "$HERE/lg/$l" "$C/$(basename "$l" | sed 's/\(\.so\.[0-9]*\)\..*/\1/')"; done
for f in libgstearcpass.so $(for l in $LG $RES; do echo "lg/$l"; done); do
	LD_LIBRARY_PATH=$C GST_REGISTRY_1_0=$C/registry.bin GST_REGISTRY_UPDATE=yes gst-inspect-1.0 "$HERE/$f" 2>&1 \
		| grep -q "Plugin Details" || { rm -rf "$C"; echo "$f does not load on this TV; nothing installed" >&2; exit 1; }
done
rm -rf "$C"

if [ -f "$D/lg-plugins.sh" ]; then sh "$D/lg-plugins.sh" unbind; fi
rm -rf "$D/lg"   # the boot hook binds every file in it
mkdir -p "$D/plugins" "$D/lg/lib" "$D/lg/res" "$B/init.d"
cp "$HERE/libgstearcpass.so" "$D/plugins/libgstearcpass.so.tmp"
mv "$D/plugins/libgstearcpass.so.tmp" "$D/plugins/libgstearcpass.so"
for f in $LG $LIBS $RES stock.sha256; do
	cp "$HERE/lg/$f" "$D/lg/$f"
done
cp "$HERE/lg-plugins.sh" "$D/lg-plugins.sh"
[ -f "$D/earcpass.conf" ] || cp "$HERE/earcpass.conf" "$D/earcpass.conf"
cp "$HERE/earcpass-boot" "$B/init.d/20-earcpass"
chmod 755 "$B/init.d/20-earcpass"
cp "$HERE/gst-overlay.sh" "$B/gst-overlay.sh"
grep -qx "$D/plugins" "$B/gst-overlay.dirs" 2>/dev/null || echo "$D/plugins" >>"$B/gst-overlay.dirs"
cp "$HERE/gst-overlay-boot" "$B/init.d/30-gst-overlay"
chmod 755 "$B/init.d/30-gst-overlay"

sh "$D/lg-plugins.sh" bind
sh "$B/gst-overlay.sh" remove >/dev/null
if ! sh "$B/gst-overlay.sh" install; then
	sh "$D/lg-plugins.sh" unbind
	rm -f "$B/init.d/20-earcpass"
	sh "$B/gst-overlay.sh" install || true
	echo "the registry overlay failed with LG's components replaced; they are back to LG's" >&2
	exit 1
fi
# LG pre-starts media pipelines, which read the registry once: stop the idle ones
for p in $(pidof starfish-media-pipeline); do
	n=$(for t in /proc/$p/task/*; do cat "$t/comm" 2>/dev/null; done | grep -vxE 'starfish-media-|tLibSystrim|tFragmentation' | wc -l)
	[ "$n" -eq 0 ] && kill "$p" && echo "stopped idle pipeline $p"
done
echo "done: start a new playback (log: /tmp/earcpass.log, settings: $D/earcpass.conf)"
