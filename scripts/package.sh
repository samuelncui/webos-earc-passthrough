#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Package the cross-built plugins and the TV scripts into a release tarball:
#   build/dist/webos-earc-passthrough-VERSION-armv7.tar.gz (+ .sha256)
# Run after scripts/ffmpeg.sh, scripts/cross-build.sh and scripts/build-tsdemux.sh.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VERSION=$(cat "$ROOT/VERSION")
NAME=webos-earc-passthrough-$VERSION-armv7
SO=$ROOT/build/armv7/libgstearcpass.so
FFMPEG_LICENSE=$ROOT/build/ffmpeg-src/COPYING.LGPLv2.1
TS=$ROOT/build/armv7/libgstearctsdemux.so
[ -f "$SO" ] || { echo "missing $SO: run scripts/cross-build.sh" >&2; exit 1; }
[ -f "$TS" ] || { echo "missing $TS: run scripts/build-tsdemux.sh" >&2; exit 1; }
[ -f "$FFMPEG_LICENSE" ] || { echo "missing $FFMPEG_LICENSE: run scripts/ffmpeg.sh" >&2; exit 1; }

DIST=$ROOT/build/dist
rm -rf "$DIST/$NAME"
mkdir -p "$DIST/$NAME"
cp "$SO" "$TS" "$ROOT/tv/install.sh" "$ROOT/tv/uninstall.sh" "$ROOT/tv/gst-overlay.sh" \
	"$ROOT/tv/gst-overlay-boot" "$ROOT/tv/earcpass.conf" "$ROOT/README.md" "$ROOT/LICENSE" \
	"$DIST/$NAME/"
{
	echo "Third-party software in libgstearcpass.so, libgstearctsdemux.so and the TV scripts"
	echo "===================================================================================="
	echo
	echo "- FFmpeg $(sed -n 's/^TAG=//p' "$ROOT/scripts/ffmpeg.sh") (libavformat, libavcodec, libavutil; spdif muxer, mlp/dca"
	echo "  parsers, truehd/mlp/dca decoders), linked statically, built without --enable-gpl and"
	echo "  --enable-nonfree: LGPL-2.1-or-later. Source: https://ffmpeg.org, build: scripts/ffmpeg.sh."
	echo "- The decoding to multichannel PCM is derived from gstlghdaudiodec.c of webos-lghd"
	echo "  (https://github.com/File48/webos-lghd, commit 727edc2): LGPL-2.1-or-later."
	echo "- tv/gst-overlay.sh and tv/gst-overlay-boot come from webos-dovi-l5fix"
	echo "  (https://github.com/samuelncui/webos-dovi-l5fix), derived from webos-lghd: LGPL-2.1-or-later."
	echo "- The passthrough's link format and converter setup follow Kodi's webOS audio passthrough"
	echo "  (https://github.com/xbmc/xbmc/pull/30556, GPL-2.0-or-later)."
	echo "- libgstearctsdemux.so is LG's MPEG-TS demuxer (tsdemux of GStreamer 1.24, gst-plugins-bad)"
	echo "  from LG's published webOS 25 source (https://github.com/lgstreamer/gstreamer-webos-25,"
	echo "  commit $(sed -n 's/^COMMIT=//p' "$ROOT/scripts/build-tsdemux.sh")), patched and built by scripts/build-tsdemux.sh:"
	echo "  LGPL-2.1-or-later."
	echo "- libgcc parts linked with -static-libgcc are covered by the GCC Runtime Library Exception."
	echo
	echo "GNU Lesser General Public License, version 2.1"
	echo "----------------------------------------------"
	cat "$FFMPEG_LICENSE"
} >"$DIST/$NAME/THIRD_PARTY_NOTICES.txt"
chmod 755 "$DIST/$NAME"/*.sh "$DIST/$NAME/gst-overlay-boot"
(cd "$DIST" && tar czf "$NAME.tar.gz" "$NAME" && sha256sum "$NAME.tar.gz" >"$NAME.tar.gz.sha256")
cat "$DIST/$NAME.tar.gz.sha256"
