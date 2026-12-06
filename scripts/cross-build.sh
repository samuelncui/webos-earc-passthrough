#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Cross-build libgstearcpass.so for 32-bit ARM webOS userlands (armel, soft-float ABI).
# Run inside the build container from the repo root, after scripts/ffmpeg.sh.
# Links against the TV's own libraries (SYSROOT, copied from the TV) with --no-undefined, so a
# symbol the TV lacks fails here rather than on the TV.
#   scripts/cross-build.sh [SYSROOT]        (default: build/sysroot)
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SYSROOT=$(cd "${1:-$ROOT/build/sysroot}" && pwd)
OUT=$ROOT/build/armv7
FF=$OUT/ffmpeg
CC=arm-linux-gnueabi-gcc
VERSION=$(cat "$ROOT/VERSION")

[ -f "$SYSROOT/lib/libc.so.6" ] || { echo "no sysroot at $SYSROOT" >&2; exit 1; }
[ -f "$FF/lib/libavformat.a" ] || { echo "no FFmpeg at $FF (scripts/ffmpeg.sh)" >&2; exit 1; }

W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
mkdir -p "$W/inc" "$W/lib"
cp "$ROOT/cross/glibconfig-armel32.h" "$W/inc/glibconfig.h"
for d in glib-2.0 gstreamer-1.0; do ln -s "/usr/include/$d" "$W/inc/$d"; done
for f in "$SYSROOT"/lib/* "$SYSROOT"/usr/lib/*; do ln -sf "$f" "$W/lib/$(basename "$f")"; done
for n in gstreamer-1.0 gobject-2.0 glib-2.0; do ln -sf "lib$n.so.0" "$W/lib/lib$n.so"; done

$CC -mcpu=cortex-a7 -mfloat-abi=softfp -mfpu=neon -O2 -fPIC -shared -std=gnu11 \
	-Wall -Wextra -Wno-unused-parameter -DPACKAGE_VERSION="\"$VERSION\"" \
	-DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_56 -DGLIB_VERSION_MAX_ALLOWED=GLIB_VERSION_2_56 \
	-I"$W/inc" -I"$W/inc/gstreamer-1.0" -I"$W/inc/glib-2.0" -I"$FF/include" \
	-o "$OUT/libgstearcpass.so" "$ROOT/src/gstearcpass.c" \
	-L"$W/lib" -Wl,-rpath-link,"$W/lib" -lgstreamer-1.0 -lgobject-2.0 -lglib-2.0 \
	"$FF/lib/libavformat.a" "$FF/lib/libavcodec.a" "$FF/lib/libavutil.a" \
	"$W/lib/libm.so.6" "$W/lib/libpthread.so.0" "$W/lib/libc.so.6" "$W/lib/ld-linux.so.3" \
	-static-libgcc -Wl,--no-undefined -Wl,--exclude-libs,ALL -Wl,-Bsymbolic -Wl,--as-needed
arm-linux-gnueabi-strip --strip-unneeded "$OUT/libgstearcpass.so"

echo "built $OUT/libgstearcpass.so"
echo "max glibc symbol: $(arm-linux-gnueabi-objdump -T "$OUT/libgstearcpass.so" | grep -oE 'GLIBC_[0-9.]+' | sort -uV | tail -1)"
echo "NEEDED: $(arm-linux-gnueabi-readelf -d "$OUT/libgstearcpass.so" | grep NEEDED | grep -oE '\[[^]]+\]' | tr '\n' ' ')"
sha256sum "$OUT/libgstearcpass.so"
