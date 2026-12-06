#!/bin/sh
# SPDX-License-Identifier: LGPL-2.1-or-later
# Cross-build build/armv7/libgstearctsdemux.so for 32-bit ARM webOS userlands (armel, soft-float
# ABI): LG's MPEG-TS demuxer (tsdemux from gst-plugins-bad 1.24, LG's published webOS 25 source),
# patched to expose Dolby TrueHD and DTS (including the DTS-HD extension) from Blu-ray M2TS files
# (192-byte packets; other transport streams stay with LG's tsdemux), and renamed so it loads next
# to LG's stock libgstmpegtsdemux.so: plugin and element earctsdemux (no tsparse), every GType name
# prefixed with "Earc", rank one above stock tsdemux.
# The demuxer source and the plugin built from it are LGPL-2.1-or-later (this script too, as its
# patches change that source).
#
# Run inside the build container from the repo root (needs network on the first run, to fetch the
# pinned source into build/gstreamer-webos-25):
#   scripts/build-tsdemux.sh [SYSROOT [TVLIBS]]   (defaults: build/sysroot, build/tsdemux-libs)
# Links against the TV's own libraries with --no-undefined, so a symbol the TV lacks fails here.
# SYSROOT is the one scripts/fetch-sysroot.sh fills; TVLIBS holds the further libraries LG's stock
# libgstmpegtsdemux.so NEEDs, copied once from the TV (only used for linking, never shipped):
#   mkdir -p build/tsdemux-libs && ssh root@TV 'cd / && tar cf - usr/lib/libgstmpegts-1.0.so.0* \
#     usr/lib/libgstcodecparsers-1.0.so.0* usr/lib/libgstpbutils-1.0.so.0* \
#     usr/lib/libgstvideo-1.0.so.0* usr/lib/libgstaudio-1.0.so.0* usr/lib/libgsttag-1.0.so.0* \
#     usr/lib/libgstbase-1.0.so.0* usr/lib/libz.so.1*' </dev/null | tar xf - -C build/tsdemux-libs
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SYSROOT=$(cd "${1:-$ROOT/build/sysroot}" && pwd)
TVLIBS=$(cd "${2:-$ROOT/build/tsdemux-libs}" && pwd)
OUT=$ROOT/build/armv7
CC=arm-linux-gnueabi-gcc

# LG's webOS 25 GStreamer monorepo (from LG's open source release WG_2.0_2), branch @1240.webos4tv
# (GStreamer 1.24.0), commit "Additional changes" of 2025-10-29.
REPO=https://github.com/lgstreamer/gstreamer-webos-25.git
COMMIT=3937f0911dd0e2b0d14364828fba5013078e4565
GST_VER=1.24.0
SRC=$ROOT/build/gstreamer-webos-25
P=$SRC/subprojects
TS=$P/gst-plugins-bad/gst/mpegtsdemux

[ -f "$SYSROOT/lib/libc.so.6" ] || { echo "no sysroot at $SYSROOT" >&2; exit 1; }
for l in gstreamer gstbase gsttag gstaudio gstpbutils gstvideo gstcodecparsers gstmpegts; do
	ls "$SYSROOT/usr/lib/lib$l-1.0.so.0" "$TVLIBS/usr/lib/lib$l-1.0.so.0" 2>/dev/null | grep -q . \
		|| { echo "lib$l-1.0.so.0 not in $SYSROOT or $TVLIBS (see the header)" >&2; exit 1; }
done

# Source: a shallow, sparse checkout of the pinned commit (headers and the demuxer only).
git() { command git -c safe.directory='*' -C "$SRC" "$@"; }
if [ "$(git rev-parse HEAD 2>/dev/null)" != "$COMMIT" ]; then
	rm -rf "$SRC"
	mkdir -p "$SRC"
	git init -q
	git remote add origin "$REPO"
	git sparse-checkout set --cone subprojects/gstreamer/gst subprojects/gstreamer/libs \
		subprojects/gst-plugins-base/gst-libs subprojects/gst-plugins-bad/gst/mpegtsdemux \
		subprojects/gst-plugins-bad/gst-libs/gst/mpegts \
		subprojects/gst-plugins-bad/gst-libs/gst/codecparsers
	git fetch -q --depth 1 --filter=blob:none origin "$COMMIT"
	git checkout -q FETCH_HEAD
fi
git diff --quiet HEAD || { echo "$SRC has local changes" >&2; exit 1; }

W=$ROOT/build/earctsdemux
rm -rf "$W"
mkdir -p "$W/src" "$W/inc/gst" "$W/lib" "$OUT"
cp "$TS"/*.c "$TS"/*.h "$W/src/"

# subst FILE COUNT OLD NEW: replace the literal text OLD by NEW in FILE; fail unless OLD occurs
# exactly COUNT times, so a changed source stops the build instead of skipping a patch.
subst() {
	OLD=$3 NEW=$4 perl -e '
		my ($f, $want) = @ARGV;
		open my $fh, "<", $f or die "$f: $!\n"; local $/; my $s = <$fh>; close $fh;
		my $n = () = $s =~ /\Q$ENV{OLD}\E/g;
		die "patch anchor found $n times in $f, expected $want:\n$ENV{OLD}\n" if $n != $want;
		$s =~ s/\Q$ENV{OLD}\E/$ENV{NEW}/g;
		open $fh, ">", $f or die "$f: $!\n"; print $fh $s; close $fh;' "$W/src/$1" "$2"
}

# TrueHD: LG compiles the Blu-ray TrueHD case out ("until we have ability to decode this codec")
# and drops the stream. Expose it; substream 0x72 is the TrueHD one, not the AC-3 core on the same
# PID. Also list audio/x-true-hd in the audio pad template.
subst tsdemux.c 1 '      case ST_BD_AUDIO_AC3_TRUE_HD:
        /* FIXME : Do not expose pad of trueHD codec until we have
         * ability to decode this codec. */
#if 0
        is_audio = TRUE;
        caps = gst_caps_new_empty_simple ("audio/x-true-hd");
        stream->target_pes_substream = 0x72;
        tag_name = GST_TAG_AUDIO_CODEC;
        codec_name = g_strdup ("TRUE HD AC-3 audio");
        break;
#endif
        goto done;
' '      case ST_BD_AUDIO_AC3_TRUE_HD:
        /* earctsdemux: exposed for earcpass; 0x72 is the TrueHD substream */
        is_audio = TRUE;
        caps = gst_caps_new_empty_simple ("audio/x-true-hd");
        stream->target_pes_substream = 0x72;
        tag_name = GST_TAG_AUDIO_CODEC;
        codec_name = g_strdup ("TRUE HD AC-3 audio");
        break;
'
subst tsdemux.c 1 '    "audio/x-ac4;" \
    DTS_AUDIO_CAPS \
' '    "audio/x-ac4;" \
    "audio/x-true-hd;" \
    DTS_AUDIO_CAPS \
'

# DTS: built with DTS_SUPPORT (config.h below); LG leaves the dts_support switch off unless the
# source answers the "dts-support" smart property, which LG's player (libpf) only ever answers with
# TRUE, and only for some apps. Default it on.
# For the Blu-ray DTS types keep both PES substreams: the core (0x71) and the DTS-HD extension
# (0x72) that carries XLL/XBR/X96, so DTS-HD MA and DTS:X frames stay complete.
subst tsdemux.c 1 '  demux->dts_support = FALSE;
' '  demux->dts_support = TRUE;
'
subst tsdemux.c 1 '          caps = gst_caps_new_empty_simple ("audio/x-dts");
          stream->target_pes_substream = 0x71;
' '          caps = gst_caps_new_empty_simple ("audio/x-dts");
          /* earctsdemux: both substreams, core 0x71 and DTS-HD extension 0x72 */
'

# Scope: Blu-ray (BDAV) M2TS only, 192-byte packets. Other transport streams (188-byte packets:
# HLS segments, IPTV, recordings, most .ts files) stay with LG's tsdemux and its live-stream
# handling, which this older source lacks; the Blu-ray stream types need the HDMV registration of
# BDAV streams anyway.
subst mpegtsbase.c 1 '    GST_STATIC_CAPS ("video/mpegts, " "systemstream = (boolean) true ")' \
	'    GST_STATIC_CAPS ("video/mpegts, systemstream = (boolean) true, packetsize = (int) 192")'

# Names: element earctsdemux (also in the unused legacy init function and the debug categories;
# the emit-stats message keeps its name), rank PRIMARY + 1 (LG's tsdemux is PRIMARY), plugin
# earctsdemux registering only that element. The GType names are prefixed through the -D flags of
# the compile below.
subst tsdemux.c 4 '"tsdemux",' '"earctsdemux",'
subst tsdemux.c 2 'GST_RANK_PRIMARY, GST_TYPE_TS_DEMUX' 'GST_RANK_PRIMARY + 1, GST_TYPE_TS_DEMUX'
subst mpegtsbase.c 2 '(mpegts_base_debug, "mpegtsbase"' '(mpegts_base_debug, "earcmpegtsbase"'
subst mpegtspacketizer.c 1 '(mpegts_packetizer_debug, "mpegtspacketizer"' \
	'(mpegts_packetizer_debug, "earcmpegtspacketizer"'
subst pesparse.c 1 '(pes_parser_debug, "pesparser"' '(pes_parser_debug, "earcpesparser"'
subst gsttsdemux.c 1 '  ret |= GST_ELEMENT_REGISTER (tsparse, plugin);
' ''
subst gsttsdemux.c 1 '    mpegtsdemux,
    "MPEG TS demuxer",' '    earctsdemux,
    "MPEG TS demuxer with TrueHD and DTS (webos-earc-passthrough)",'

# Headers: LG's own (core with LG's additions such as gst_element_get_smart_properties, plugins-base,
# mpegts, codecparsers) plus the files meson would generate; the TV's GLib is 2.78.
cp "$ROOT/cross/glibconfig-armel32.h" "$W/inc/glibconfig.h"
ln -s /usr/include/glib-2.0 "$W/inc/glib-2.0"
sed -e 's/@GST_DISABLE_GST_DEBUG_DEFINE@/#undef GST_DISABLE_GST_DEBUG/' \
	-e 's/@GST_DISABLE_PARSE_DEFINE@/#undef GST_DISABLE_PARSE/' \
	-e 's/@GST_DISABLE_REGISTRY_DEFINE@/#undef GST_DISABLE_REGISTRY/' \
	-e 's/@GST_DISABLE_PLUGIN_DEFINE@/#undef GST_DISABLE_PLUGIN/' \
	-e 's/@GST_DISABLE_[A-Z_]*_DEFINE@/0/' "$P/gstreamer/gst/gstconfig.h.in" >"$W/inc/gst/gstconfig.h"
IFS=. read -r MAJ MIN MIC <<EOF
$GST_VER
EOF
sed -e "s/@GST_VERSION_MAJOR@/$MAJ/; s/@GST_VERSION_MINOR@/$MIN/; s/@GST_VERSION_MICRO@/$MIC/" \
	-e 's/@GST_VERSION_NANO@/0/' "$P/gstreamer/gst/gstversion.h.in" >"$W/inc/gst/gstversion.h"
mkdir -p "$W/inc/gst/pbutils"
sed -e "s/@PACKAGE_VERSION_MAJOR@/$MAJ/; s/@PACKAGE_VERSION_MINOR@/$MIN/" \
	-e "s/@PACKAGE_VERSION_MICRO@/$MIC/; s/@PACKAGE_VERSION_NANO@/0/" \
	"$P/gst-plugins-base/gst-libs/gst/pbutils/gstpluginsbaseversion.h.in" \
	>"$W/inc/gst/pbutils/gstpluginsbaseversion.h"
# mkenums OUT PRELUDE DECORATOR HEADER...: the enum GType declarations of meson's
# gnome.mkenums_simple (header only; the code is in the TV's libraries). glib-mkenums cannot parse
# the values of a few multi-line enums; only their names are used here, so its warnings go to a log.
mkenums() {
	out=$W/inc/gst/$1 prelude=$2 deco=$3
	shift 3
	mkdir -p "$(dirname "$out")"
	glib-mkenums --fhead "#pragma once
#include <glib-object.h>
#include <$prelude>
G_BEGIN_DECLS
" --vhead "$deco GType @enum_name@_get_type (void);
#define @ENUMPREFIX@_TYPE_@ENUMSHORT@ (@enum_name@_get_type ())
" --ftail "G_END_DECLS
" "$@" >"$out" 2>>"$W/mkenums.log"
}
B=$P/gst-plugins-base/gst-libs/gst
mkenums gstenumtypes.h gst/gstconfig.h GST_API $(ls "$P"/gstreamer/gst/*.h | grep -v private)
mkenums tag/tag-enumtypes.h gst/tag/tag-prelude.h GST_TAG_API "$B"/tag/*.h
mkenums pbutils/pbutils-enumtypes.h gst/pbutils/pbutils-prelude.h GST_PBUTILS_API "$B"/pbutils/*.h
mkenums audio/audio-enumtypes.h gst/audio/audio-prelude.h GST_AUDIO_API \
	$(ls "$B"/audio/*.h | grep -v private)
mkenums video/video-enumtypes.h gst/video/video-prelude.h GST_VIDEO_API \
	$(ls "$B"/video/*.h | grep -v private)
mkenums mpegts/gstmpegts-enumtypes.h gst/mpegts/mpegts-prelude.h GST_MPEGTS_API \
	"$P"/gst-plugins-bad/gst-libs/gst/mpegts/*.h
cat >"$W/inc/config.h" <<EOF
#define VERSION "$GST_VER"
#define PACKAGE "gst-plugins-bad"
#define PACKAGE_VERSION "$GST_VER"
#define GETTEXT_PACKAGE "gst-plugins-bad-1.0"
#define ENABLE_NLS 1
#define GST_API_VERSION "1.0"
#define GST_LICENSE "LGPL"
#define GST_PACKAGE_NAME "GStreamer Bad Plug-ins (LG webOS 25 source, webos-earc-passthrough patches)"
#define GST_PACKAGE_ORIGIN "$REPO"
#define DTS_SUPPORT 1
EOF

for f in "$SYSROOT"/lib/* "$SYSROOT"/usr/lib/* "$TVLIBS"/lib/* "$TVLIBS"/usr/lib/*; do
	[ -e "$f" ] && ln -sf "$f" "$W/lib/$(basename "$f")"
done
LIBS="gstmpegts-1.0 gstcodecparsers-1.0 gstpbutils-1.0 gsttag-1.0 gstaudio-1.0 gstbase-1.0
	gstreamer-1.0 gobject-2.0 glib-2.0"
for n in $LIBS; do ln -sf "lib$n.so.0" "$W/lib/lib$n.so"; done

cd "$W/src"
$CC -mcpu=cortex-a7 -mfloat-abi=softfp -mfpu=neon -O2 -fPIC -shared -std=gnu11 \
	-fvisibility=hidden -fno-strict-aliasing -ffile-prefix-map="$W/src/"= -Wall \
	-DHAVE_CONFIG_H -DGST_USE_UNSTABLE_API \
	-DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_64 -DGLIB_VERSION_MAX_ALLOWED=GLIB_VERSION_2_78 \
	-DGstTSDemux=EarcGstTSDemux -DGstTSDemuxClass=EarcGstTSDemuxClass \
	-DMpegTSBase=EarcMpegTSBase -DMpegTSBaseClass=EarcMpegTSBaseClass \
	-DMpegTSPacketizer2=EarcMpegTSPacketizer2 -DMpegTSPacketizer2Class=EarcMpegTSPacketizer2Class \
	-I"$W/inc" -I"$W/inc/glib-2.0" -I"$P/gstreamer" -I"$P/gstreamer/libs" \
	-I"$P/gst-plugins-base/gst-libs" -I"$P/gst-plugins-bad/gst-libs" \
	-o "$OUT/libgstearctsdemux.so" \
	gsttsdemux.c tsdemux.c mpegtsbase.c mpegtspacketizer.c pesparse.c \
	-L"$W/lib" -Wl,-rpath-link,"$W/lib" $(for n in $LIBS; do printf -- '-l%s ' "$n"; done) \
	"$W/lib/libm.so.6" "$W/lib/libc.so.6" "$W/lib/ld-linux.so.3" \
	-static-libgcc -Wl,--no-undefined -Wl,--exclude-libs,ALL -Wl,-Bsymbolic -Wl,--as-needed
arm-linux-gnueabi-strip --strip-unneeded "$OUT/libgstearctsdemux.so"

# Checks: the new caps are in, no stock name is left, only the plugin descriptor is exported.
SO=$OUT/libgstearctsdemux.so
arm-linux-gnueabi-strings -a "$SO" >"$W/strings.txt"
for s in audio/x-true-hd audio/x-dts earctsdemux EarcGstTSDemux EarcMpegTSBase EarcMpegTSPacketizer2; do
	grep -qx "$s" "$W/strings.txt" || { echo "missing string $s" >&2; exit 1; }
done
for s in tsparse mpegtsdemux GstTSDemux MpegTSBase MpegTSPacketizer2 MpegTSParse2; do
	! grep -qx "$s" "$W/strings.txt" || { echo "stock name $s left" >&2; exit 1; }
done
EXPORTS=$(arm-linux-gnueabi-objdump -T "$SO" | awk '$2 == "g" && $4 != "*UND*" { print $NF }' | sort)
[ "$EXPORTS" = "$(printf 'gst_plugin_earctsdemux_get_desc\ngst_plugin_earctsdemux_register')" ] \
	|| { echo "unexpected exports: $EXPORTS" >&2; exit 1; }

echo "built $SO ($(wc -c <"$SO") bytes) from $REPO $COMMIT"
echo "max glibc symbol: $(arm-linux-gnueabi-objdump -T "$SO" | grep -oE 'GLIBC_[0-9.]+' | sort -uV | tail -1)"
echo "NEEDED: $(arm-linux-gnueabi-readelf -d "$SO" | grep NEEDED | grep -oE '\[[^]]+\]' | tr '\n' ' ')"
sha256sum "$SO"
