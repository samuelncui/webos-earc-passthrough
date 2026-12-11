#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Cross-build libgstearcpass.so for 32-bit ARM webOS userlands (armel, soft-float ABI).
# Run inside the build container from the repo root, after scripts/ffmpeg.sh. Links against the
# TV's own libraries (SYSROOT, copied from the TV by scripts/fetch-sysroot.sh) with --no-undefined,
# so a symbol the TV lacks fails here rather than on the TV.
#   scripts/cross-build.sh [SYSROOT]        (default: build/sysroot)
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SYSROOT=$(cd "${1:-$ROOT/build/sysroot}" && pwd)
OUT=$ROOT/build/armv7
FF=$OUT/ffmpeg
CC=arm-linux-gnueabi-gcc
VERSION=$(cat "$ROOT/VERSION")
LIBS="gstreamer-1.0 gobject-2.0 glib-2.0"

[ -f "$SYSROOT/lib/libc.so.6" ] || { echo "no sysroot at $SYSROOT" >&2; exit 1; }
[ -f "$FF/lib/libavformat.a" ] || { echo "no FFmpeg at $FF (scripts/ffmpeg.sh)" >&2; exit 1; }
for n in $LIBS; do
	[ -e "$SYSROOT/usr/lib/lib$n.so.0" ] || { echo "lib$n.so.0 not in $SYSROOT (scripts/fetch-sysroot.sh)" >&2; exit 1; }
done
# LG's module IPC library (src/lgkdec.c: the TV's own audio decoder)
for f in libaa.so.2 libaabase.so.1 libaudcommon.so.1; do
	[ -e "$SYSROOT/usr/lib/$f" ] || { echo "$f not in $SYSROOT (scripts/fetch-sysroot.sh)" >&2; exit 1; }
done

W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
mkdir -p "$W/inc" "$W/lib"
cp "$ROOT/cross/glibconfig-armel32.h" "$W/inc/glibconfig.h"
for d in glib-2.0 gstreamer-1.0; do ln -s "/usr/include/$d" "$W/inc/$d"; done
for f in "$SYSROOT"/lib/* "$SYSROOT"/usr/lib/*; do ln -sf "$f" "$W/lib/$(basename "$f")"; done
for n in $LIBS; do ln -sf "lib$n.so.0" "$W/lib/lib$n.so"; done

SO=$OUT/libgstearcpass.so
$CC -mcpu=cortex-a7 -mfloat-abi=softfp -mfpu=neon -O2 -fPIC -shared -std=gnu11 \
	-fvisibility=hidden -Wall -Wextra -Wno-unused-parameter -DPACKAGE_VERSION="\"$VERSION\"" \
	-DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_56 -DGLIB_VERSION_MAX_ALLOWED=GLIB_VERSION_2_56 \
	-I"$W/inc" -I"$W/inc/gstreamer-1.0" -I"$W/inc/glib-2.0" -I"$FF/include" \
	-o "$SO" "$ROOT/src/gstearcpass.c" "$ROOT/src/lgkdec.c" \
	-L"$W/lib" -Wl,-rpath-link,"$W/lib" $(for n in $LIBS; do printf -- '-l%s ' "$n"; done) \
	"$FF/lib/libavformat.a" "$FF/lib/libavcodec.a" "$FF/lib/libavutil.a" \
	"$W/lib/libaa.so.2" "$W/lib/libaabase.so.1" "$W/lib/libaudcommon.so.1" \
	"$W/lib/libm.so.6" "$W/lib/libpthread.so.0" "$W/lib/libc.so.6" "$W/lib/ld-linux.so.3" \
	-static-libgcc -Wl,--no-undefined -Wl,--exclude-libs,ALL -Wl,-Bsymbolic -Wl,--as-needed
arm-linux-gnueabi-strip --strip-unneeded "$SO"

# Check: only the plugin descriptor is exported.
EXPORTS=$(arm-linux-gnueabi-objdump -T "$SO" | awk '$2 == "g" && $4 != "*UND*" { print $NF }' | sort)
[ "$EXPORTS" = "$(printf 'gst_plugin_earcpass_get_desc\ngst_plugin_earcpass_register')" ] \
	|| { echo "unexpected exports: $EXPORTS" >&2; exit 1; }

echo "built $SO"
echo "max glibc symbol: $(arm-linux-gnueabi-objdump -T "$SO" | grep -oE 'GLIBC_[0-9.]+' | sort -uV | tail -1)"
echo "NEEDED: $(arm-linux-gnueabi-readelf -d "$SO" | grep NEEDED | grep -oE '\[[^]]+\]' | tr '\n' ' ')"
sha256sum "$SO"
