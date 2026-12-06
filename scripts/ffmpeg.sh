#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the minimal static FFmpeg the plugin uses: libavformat's IEC 61937 (spdif) muxer for
# passthrough, the TrueHD/MLP and DTS decoders for decoding to PCM, the
# TrueHD (mlp) and DTS (dca) parsers that split the demuxer's blocks into frames, and
# the parts of libavcodec/libavutil they need. LGPL configuration (no --enable-gpl/nonfree).
# Run inside the build container from the repo root.
#   scripts/ffmpeg.sh            -> build/ffmpeg-src, build/armv7/ffmpeg
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=$ROOT/build/ffmpeg-src
OUT=$ROOT/build/armv7/ffmpeg
TAG=n7.1
[ -d "$SRC" ] || git clone -q --depth 1 --branch "$TAG" https://github.com/FFmpeg/FFmpeg.git "$SRC"
cd "$SRC"
./configure --enable-cross-compile --cross-prefix=arm-linux-gnueabi- --arch=arm --cpu=cortex-a7 \
	--target-os=linux --enable-pic --disable-everything --enable-muxer=spdif --enable-parser=mlp,dca \
	--enable-decoder=truehd,mlp,dca \
	--enable-static --disable-shared --disable-programs --disable-doc --disable-avdevice \
	--disable-swscale --disable-postproc --disable-avfilter --disable-swresample --disable-network \
	--disable-autodetect --disable-iconv --extra-cflags='-mfloat-abi=softfp -mfpu=neon' \
	--prefix="$OUT" >/dev/null
grep -E '^#define CONFIG_(GPL|NONFREE|SPDIF_MUXER|MLP_PARSER|DCA_PARSER|TRUEHD_DECODER|MLP_DECODER|DCA_DECODER) ' config.h config_components.h
make -j"$(nproc)" >/dev/null
make install >/dev/null
echo "built $OUT"
