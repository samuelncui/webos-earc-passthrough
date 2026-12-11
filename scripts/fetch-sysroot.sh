#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Copy the libraries the plugin links against from your rooted TV into SYSROOT
# (default build/sysroot). They are only used for linking and never shipped.
#   scripts/fetch-sysroot.sh root@TV_IP [SYSROOT]
# Derived from scripts/fetch-sysroot.sh of webos-dovi-l5fix (LGPL-2.1-or-later).
set -eu
HOST=${1:?usage: fetch-sysroot.sh root@TV_IP [SYSROOT]}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${2:-$ROOT/build/sysroot}
mkdir -p "$OUT"
ssh "$HOST" 'cd / && tar cf - lib/ld-linux.so.3 lib/libc.so.6 lib/libm.so.6 lib/libpthread.so.0 \
	lib/libdl.so.2 lib/librt.so.1 usr/lib/libgstreamer-1.0.so.0* usr/lib/libgobject-2.0.so.0* \
	usr/lib/libglib-2.0.so.0* usr/lib/libffi.so.8* usr/lib/libgstbase-1.0.so.0* \
	usr/lib/libgsttag-1.0.so.0* usr/lib/libgstaudio-1.0.so.0* usr/lib/libgstvideo-1.0.so.0* \
	usr/lib/libgstpbutils-1.0.so.0* usr/lib/libgstcodecparsers-1.0.so.0* \
	usr/lib/libgstmpegts-1.0.so.0* usr/lib/libgstriff-1.0.so.0* \
	usr/lib/libgstrtp-1.0.so.0* usr/lib/libgstsubtitle-1.0.so.0* usr/lib/libz.so.1* \
	usr/lib/libgio-2.0.so.0* usr/lib/libgmodule-2.0.so.0* usr/lib/libmount.so.1* \
	usr/lib/libgcc_s.so.1 usr/lib/libsoup-2.4.so.1* usr/lib/libxml2.so.2* usr/lib/libcrypto.so.3 \
	usr/lib/libgstnet-1.0.so.0* usr/lib/libgstapp-1.0.so.0* usr/lib/libaa.so.2* \
	usr/lib/libaabase.so.1* usr/lib/libaudcommon.so.1* usr/lib/liblogs.so.2*' </dev/null | tar xf - -C "$OUT"
ls "$OUT/lib" "$OUT/usr/lib"
