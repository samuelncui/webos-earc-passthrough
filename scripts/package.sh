#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Package the cross-built plugins and the TV scripts into a release tarball:
#   build/dist/webos-earc-passthrough-VERSION-armv7.tar.gz (+ .sha256)
# Run after scripts/ffmpeg.sh, scripts/cross-build.sh, scripts/build-lg-plugins.sh and (on the host)
# scripts/fetch-stock.sh.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VERSION=$(cat "$ROOT/VERSION")
NAME=webos-earc-passthrough-$VERSION-armv7
SO=$ROOT/build/armv7/libgstearcpass.so
LG=$ROOT/build/armv7/lg
FFMPEG_LICENSE=$ROOT/build/ffmpeg-src/COPYING.LGPLv2.1
[ -f "$SO" ] || { echo "missing $SO: run scripts/cross-build.sh" >&2; exit 1; }
for f in libgstisomp4.so libgstmpegtsdemux.so libgstavi.so libgstmpegpsdemux.so libgstwavparse.so \
	libgsttypefindfunctions.so libgstaudioparsers.so lib/libgstriff-1.0.so.0.2410.0 res/libgstadaptiveng.so; do
	[ -f "$LG/$f" ] || { echo "missing $LG/$f: run scripts/build-lg-plugins.sh" >&2; exit 1; }
done
[ -f "$FFMPEG_LICENSE" ] || { echo "missing $FFMPEG_LICENSE: run scripts/ffmpeg.sh" >&2; exit 1; }
[ -f "$LG/stock.sha256" ] || { echo "missing $LG/stock.sha256: run scripts/fetch-stock.sh root@TV" >&2; exit 1; }

DIST=$ROOT/build/dist
rm -rf "$DIST/$NAME"
mkdir -p "$DIST/$NAME/lg/lib" "$DIST/$NAME/lg/res"
cp "$SO" "$ROOT/tv/install.sh" "$ROOT/tv/uninstall.sh" "$ROOT/tv/lg-plugins.sh" \
	"$ROOT/tv/earcpass-boot" "$ROOT/tv/gst-overlay.sh" "$ROOT/tv/gst-overlay-boot" \
	"$ROOT/tv/earcpass.conf" "$ROOT/README.md" "$ROOT/INSTALL.md" "$ROOT/KNOWN_ISSUES.md" \
	"$ROOT/LICENSE" "$DIST/$NAME/"
cp "$LG"/*.so "$LG"/stock.sha256 "$DIST/$NAME/lg/"
cp "$LG"/lib/* "$DIST/$NAME/lg/lib/"
cp "$LG"/res/* "$DIST/$NAME/lg/res/"
OSS=$(sed -n 's/^OSS_FORM="\(.*\)"/\1/p' "$ROOT/scripts/build-lg-plugins.sh")
{
	echo "Third-party software in this release"
	echo "===================================="
	echo
	echo "libgstearcpass.so is distributed under GPL-2.0-or-later (see LICENSE); the LGPL-2.1-or-later"
	echo "parts in it are included under that license's terms:"
	echo
	echo "- FFmpeg $(sed -n 's/^TAG=//p' "$ROOT/scripts/ffmpeg.sh") (libavformat, libavcodec, libavutil; spdif muxer, mlp/dca"
	echo "  parsers, truehd/mlp/dca decoders), linked statically, built without --enable-gpl and"
	echo "  --enable-nonfree: LGPL-2.1-or-later. Source: https://ffmpeg.org, build: scripts/ffmpeg.sh."
	echo "- The decoding with FFmpeg is derived from gstlghdaudiodec.c of webos-lghd"
	echo "  (https://github.com/File48/webos-lghd, commit 727edc2): LGPL-2.1-or-later."
	echo "- The passthrough's link format follows Kodi's webOS audio passthrough"
	echo "  (https://github.com/xbmc/xbmc/pull/30556, GPL-2.0-or-later)."
	echo "- libgcc parts linked with -static-libgcc are covered by the GCC Runtime Library Exception."
	echo
	echo "lg/libgstisomp4.so, lg/libgstmpegtsdemux.so, lg/libgstavi.so, lg/libgstmpegpsdemux.so, lg/libgstwavparse.so,"
	echo "lg/libgsttypefindfunctions.so, lg/libgstaudioparsers.so, lg/lib/libgstriff-1.0.so.0.2410.0"
	echo "and lg/res/libgstadaptiveng.so (LG's gst-adaptive-ng)"
	echo "are GStreamer plugins and a library (gst-plugins-base, -good, -bad and gst-adaptive-ng 1.24.10) from LG's"
	echo "published webOS 26 source, LG Open Source Center (https://opensource.lge.com), model"
	echo "OLED65G6PSA, release \"webOS26 WO 2.0\" ($OSS), member packaging/gstreamer12410.tar.gz,"
	echo "patched and built by scripts/build-lg-plugins.sh of webos-earc-passthrough: LGPL-2.1-or-later."
	echo
	echo "tv/gst-overlay.sh and tv/gst-overlay-boot come from webos-dovi-l5fix"
	echo "(https://github.com/samuelncui/webos-dovi-l5fix), derived from webos-lghd: LGPL-2.1-or-later."
	echo
	echo "GNU Lesser General Public License, version 2.1"
	echo "----------------------------------------------"
	cat "$FFMPEG_LICENSE"
} >"$DIST/$NAME/THIRD_PARTY_NOTICES.txt"
chmod 755 "$DIST/$NAME"/*.sh "$DIST/$NAME/gst-overlay-boot" "$DIST/$NAME/earcpass-boot"
(cd "$DIST" && tar czf "$NAME.tar.gz" "$NAME" && sha256sum "$NAME.tar.gz" >"$NAME.tar.gz.sha256")
cat "$DIST/$NAME.tar.gz.sha256"
