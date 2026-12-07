#!/bin/sh
# SPDX-License-Identifier: LGPL-2.1-or-later
# Cross-build patched copies of four of LG's GStreamer plugins for 32-bit ARM webOS userlands
# (armel, soft-float ABI) into build/armv7/lg/, from LG's published webOS 26 source (GStreamer
# 1.24.10, the version on the TV):
#   libgstisomp4.so       qtdemux and the MP4 muxers (MP4, MOV)
#   libgstmpegtsdemux.so  tsdemux and tsparse (TS, Blu-ray M2TS)
#   libgstavi.so          avidemux, avimux, avisubtitle
#   libgstmpegpsdemux.so  mpegpsdemux (VOB, MPG)
# Each is built with the build switches the TV's own binaries show, plus DTS, which LG turns off
# ("Disable DTS audio codec ... since 25Y model"): DTS tracks are handed over whatever LG's player
# answers to the demuxers' "dts-support" query. The TS demuxer also exposes Blu-ray TrueHD, keeps
# both substreams of Blu-ray DTS (core and DTS-HD extension), and takes stream types 0x82 and 0x83
# without a registration of their own (as ffmpeg writes them) as DTS and TrueHD. Plugin and element
# names are LG's: tv/install.sh bind-mounts the files over LG's, so LG's player treats them as its
# own. The source and these builds are LGPL-2.1-or-later (this script too, as its patches change
# that source).
#
# Run inside the build container from the repo root, after scripts/fetch-sysroot.sh. The first run
# needs network: it streams part 2 of LG's source release (3.9 GB) and keeps the GStreamer package
# from it (1.6 GB, checked by SHA-256) in build/webos26.
#   scripts/build-demuxers.sh [SYSROOT]        (default: build/sysroot)
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SYSROOT=$(cd "${1:-$ROOT/build/sysroot}" && pwd)
OUT=$ROOT/build/armv7/lg
CC=arm-linux-gnueabi-gcc
GST_VER=1.24.10

# LG Open Source Center, model OLED65G6PSA, release "webOS26 WO 2.0" (2026-06-10), file 2 of 4,
# member packaging/gstreamer12410.tar.gz (LG's GStreamer tree, gstreamer/gstreamer.tar.gz in it).
OSS=https://opensource.lge.com
OSS_FORM="osSeq=512513&fileType=Op&fileIdx=2&modelName=OLED65G6PSA"
PKG=packaging/gstreamer12410.tar.gz
PKG_SHA256=426db34e8676faca81c5e684764c9d796c885d6ce2636abf2d64b429f79485e4
SRC=$ROOT/build/webos26
P=$SRC/gstreamer/subprojects

[ -f "$SYSROOT/lib/libc.so.6" ] || { echo "no sysroot at $SYSROOT (scripts/fetch-sysroot.sh)" >&2; exit 1; }

# Source: download once, check, extract the parts the four plugins build from.
mkdir -p "$SRC"
if ! echo "$PKG_SHA256  $SRC/$PKG" | sha256sum -c --status - 2>/dev/null; then
	url=$(curl -sf -X POST -H 'X-Requested-With: XMLHttpRequest' -d "$OSS_FORM" \
		"$OSS/download/releaseFileDownloadUrl" | sed -n 's/.*"data":"\([^"]*\)".*/\1/p')
	[ -n "$url" ] || { echo "LG's open source site gave no download link" >&2; exit 1; }
	echo "fetching $PKG from LG's webOS 26 source release (streams 3.9 GB)"
	curl -sf "$url" | tar xzf - -C "$SRC" "$PKG"
	echo "$PKG_SHA256  $SRC/$PKG" | sha256sum -c - >/dev/null || { echo "$PKG: checksum mismatch" >&2; exit 1; }
	rm -f "$SRC/extracted"
fi
if [ ! -f "$SRC/extracted" ]; then
	rm -rf "$SRC/gstreamer"
	tar xzf "$SRC/$PKG" -O gstreamer/gstreamer.tar.gz | tar xzf - -C "$SRC" --wildcards \
		'gstreamer/subprojects/gstreamer/gst/*' 'gstreamer/subprojects/gstreamer/libs/*' \
		'gstreamer/subprojects/gst-plugins-base/gst-libs/*' \
		'gstreamer/subprojects/gst-plugins-good/gst/isomp4/*' 'gstreamer/subprojects/gst-plugins-good/gst/avi/*' \
		'gstreamer/subprojects/gst-plugins-bad/gst/mpegtsdemux/*' 'gstreamer/subprojects/gst-plugins-bad/gst/mpegdemux/*' \
		'gstreamer/subprojects/gst-plugins-bad/gst-libs/gst/mpegts/*' \
		'gstreamer/subprojects/gst-plugins-bad/gst-libs/gst/codecparsers/*'
	touch "$SRC/extracted"
fi

W=$ROOT/build/lgplugins
rm -rf "$W"
mkdir -p "$W/inc/gst" "$W/lib" "$OUT"
cp -r "$P/gst-plugins-good/gst/isomp4" "$P/gst-plugins-good/gst/avi" "$W/"
cp -r "$P/gst-plugins-bad/gst/mpegtsdemux" "$P/gst-plugins-bad/gst/mpegdemux" "$W/"

# subst FILE COUNT OLD NEW: replace the literal text OLD by NEW in FILE (relative to $W); fail
# unless OLD occurs exactly COUNT times, so a changed source stops the build instead of skipping a
# patch.
subst() {
	OLD=$3 NEW=$4 perl -e '
		my ($f, $want) = @ARGV;
		open my $fh, "<", $f or die "$f: $!\n"; local $/; my $s = <$fh>; close $fh;
		my $n = () = $s =~ /\Q$ENV{OLD}\E/g;
		die "patch anchor found $n times in $f, expected $want:\n$ENV{OLD}\n" if $n != $want;
		$s =~ s/\Q$ENV{OLD}\E/$ENV{NEW}/g;
		open $fh, ">", $f or die "$f: $!\n"; print $fh $s; close $fh;' "$W/$1" "$2"
}

# DTS: on by default, and no longer asked of LG's player (which answers no since the 2025 models).
subst isomp4/qtdemux.c 1 '  qtdemux->dts_support = FALSE;' '  qtdemux->dts_support = TRUE;'
subst isomp4/qtdemux.c 1 '      "dts-support", &qtdemux->dts_support,
' ''
subst avi/gstavidemux.c 1 '  avi->dts_support = FALSE;' '  avi->dts_support = TRUE;'
subst avi/gstavidemux.c 1 '          "dts-support", &avi->dts_support,
' ''
# AVI: LG's riff library (shared, not replaced) maps no DTS either (the same switch); map the DTS
# WAVE format (0x2001) here, also as the subformat of WAVE_FORMAT_EXTENSIBLE (multichannel).
subst avi/gstavidemux.c 1 '      caps = gst_riff_create_audio_caps (stream->strf.auds->format,
          stream->strh, stream->strf.auds, stream->extradata,
          stream->initdata, &codec_name, NULL);' '      guint8 guid[16];
      if (stream->strf.auds->format == GST_RIFF_WAVE_FORMAT_DTS
          || (stream->strf.auds->format == GST_RIFF_WAVE_FORMAT_EXTENSIBLE
              && stream->extradata && gst_buffer_extract (stream->extradata, 6, guid, 16) == 16
              && !memcmp (guid, "\x01\x20\x00\x00\x00\x00\x10\x00\x80\x00\x00\xaa\x00\x38\x9b\x71",
                  16))) {
        /* webos-earc-passthrough: LG'"'"'s riff library maps no DTS */
        caps = gst_caps_new_empty_simple ("audio/x-dts");
        codec_name = g_strdup ("DTS audio");
      } else
        caps = gst_riff_create_audio_caps (stream->strf.auds->format,
            stream->strh, stream->strf.auds, stream->extradata,
            stream->initdata, &codec_name, NULL);'
subst mpegdemux/gstmpegdemux.c 1 '  demux->dts_support = FALSE;' '  demux->dts_support = TRUE;'
subst mpegdemux/gstmpegdemux.c 1 '      "dts-support", &demux->dts_support, NULL);' '      NULL);'
subst mpegtsdemux/tsdemux.c 1 '  demux->dts_support = FALSE;' '  demux->dts_support = TRUE;'
subst mpegtsdemux/tsdemux.c 1 '      "dtcpip-playback", &demux->dtcpip_playback, "dts-support",
      &demux->dts_support, NULL);' '      "dtcpip-playback", &demux->dtcpip_playback, NULL);'

# Blu-ray TrueHD: LG compiles the case out ("until we have ability to decode this codec") and
# drops the stream. Expose it; substream 0x72 is the TrueHD one, not the AC-3 core on the same PID.
subst mpegtsdemux/tsdemux.c 1 '      case ST_BD_AUDIO_AC3_TRUE_HD:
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
        /* webos-earc-passthrough: exposed; 0x72 is the TrueHD substream */
        is_audio = TRUE;
        caps = gst_caps_new_empty_simple ("audio/x-true-hd");
        stream->target_pes_substream = 0x72;
        tag_name = GST_TAG_AUDIO_CODEC;
        codec_name = g_strdup ("TRUE HD AC-3 audio");
        break;
'
subst mpegtsdemux/tsdemux.c 1 '    "audio/x-ac4;" \
    DTS_AUDIO_CAPS \
' '    "audio/x-ac4;" \
    "audio/x-true-hd;" \
    DTS_AUDIO_CAPS \
'
# Blu-ray DTS: keep both PES substreams, the core (0x71) and the DTS-HD extension (0x72) that
# carries XLL/XBR/X96, so DTS-HD MA and DTS:X frames stay complete.
subst mpegtsdemux/tsdemux.c 1 '          caps = gst_caps_new_empty_simple ("audio/x-dts");
          stream->target_pes_substream = 0x71;
' '          caps = gst_caps_new_empty_simple ("audio/x-dts");
          /* webos-earc-passthrough: both substreams, core 0x71 and DTS-HD extension 0x72 */
'
# Other transport streams: DTS and TrueHD under the Blu-ray stream types without the HDMV
# registration (ffmpeg's .ts files, many remuxes) are dropped by the stock demuxer. Take them when
# the stream has no registration of its own and the program is not ATSC (which uses 0x82 for
# subtitles and 0x83 for data); 0x83 stays LPCM where LG takes it as such (Miracast, an LPCM
# descriptor).
subst mpegtsdemux/tsdemux.c 1 '        codec_name = g_strdup ("2-ch LPCM audio via IEEE1394 Bus");
      }
      break;' '        codec_name = g_strdup ("2-ch LPCM audio via IEEE1394 Bus");
      } else if (bstream->registration_id == 0
          && program->registration_id != DRF_ID_GA94) {
        /* webos-earc-passthrough: otherwise TrueHD, as ffmpeg and remuxes write it */
        is_audio = TRUE;
        caps = gst_caps_new_empty_simple ("audio/x-true-hd");
        tag_name = GST_TAG_AUDIO_CODEC;
        codec_name = g_strdup ("TRUE HD audio");
      }
      break;'
subst mpegtsdemux/tsdemux.c 1 '#ifdef DTS_SUPPORT
    case ST_PS_AUDIO_DTS:
      if (demux->dts_support) {' '#ifdef DTS_SUPPORT
    case ST_BD_AUDIO_DTS:
      /* webos-earc-passthrough: DTS outside Blu-ray, as ffmpeg and remuxes write it */
      if (bstream->registration_id != 0 || program->registration_id == DRF_ID_GA94)
        break;
      /* fall through */
    case ST_PS_AUDIO_DTS:
      if (demux->dts_support) {'

# Headers: LG's own (core, plugins-base, mpegts, codecparsers) plus the files meson would generate;
# the TV's GLib is 2.78.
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
mkenums rtp/gstrtp-enumtypes.h gst/rtp/rtp-prelude.h GST_RTP_API "$B"/rtp/*.h
mkenums mpegts/gstmpegts-enumtypes.h gst/mpegts/mpegts-prelude.h GST_MPEGTS_API \
	"$P"/gst-plugins-bad/gst-libs/gst/mpegts/*.h
# config.h per module: what the plugins read from meson's configuration (DTS on, as above)
config() {
	cat <<EOF
#define VERSION "$GST_VER"
#define PACKAGE "$1"
#define PACKAGE_VERSION "$GST_VER"
#define GETTEXT_PACKAGE "$1-1.0"
#define GST_API_VERSION "1.0"
#define GST_LICENSE "LGPL"
#define GST_PACKAGE_NAME "LG webOS 26 GStreamer ($1), webos-earc-passthrough patches"
#define GST_PACKAGE_ORIGIN "$OSS"
#define PACKAGE_BUGREPORT "https://gitlab.freedesktop.org/gstreamer/gstreamer/issues/new"
#define DTS_SUPPORT 1
EOF
}
mkdir -p "$W/good" "$W/bad"
{ config gst-plugins-good; echo '#define HAVE_ZLIB 1'; echo '#define IAMF_SUPPORT 1'; } >"$W/good/config.h"
config gst-plugins-bad >"$W/bad/config.h"

for f in "$SYSROOT"/lib/* "$SYSROOT"/usr/lib/*; do ln -sf "$f" "$W/lib/$(basename "$f")"; done
for f in "$W"/lib/lib*.so.[0-9]*; do
	n=$(basename "$f" | sed 's/\.so\..*//')
	[ -e "$W/lib/$n.so" ] || ln -s "$(basename "$f")" "$W/lib/$n.so"
done

# plugin NAME MODULE "SOURCES" "LIBS" FLAGS...: libgstNAME.so from $W/NAME-dir sources
plugin() {
	name=$1 dir=$2 module=$3 sources=$4 libs=$5
	shift 5
	so=$OUT/libgst$name.so
	(cd "$W/$dir" && $CC -mcpu=cortex-a7 -mfloat-abi=softfp -mfpu=neon -O2 -fPIC -shared -std=gnu11 \
		-fvisibility=hidden -fno-strict-aliasing -ffile-prefix-map="$W/"= -w \
		-DHAVE_CONFIG_H -D_GNU_SOURCE "$@" \
		-DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_64 -DGLIB_VERSION_MAX_ALLOWED=GLIB_VERSION_2_78 \
		-I"$W/$module" -I. -I"$W/inc" -I"$W/inc/glib-2.0" -I"$P/gstreamer" -I"$P/gstreamer/libs" \
		-I"$P/gst-plugins-base/gst-libs" -I"$P/gst-plugins-bad/gst-libs" \
		-o "$so" $sources \
		-L"$W/lib" -Wl,-rpath-link,"$W/lib" $(for l in $libs gstreamer-1.0 gobject-2.0 glib-2.0; do printf -- '-l%s ' "$l"; done) \
		"$W/lib/libm.so.6" "$W/lib/libc.so.6" "$W/lib/ld-linux.so.3" \
		-static-libgcc -Wl,--no-undefined -Wl,-Bsymbolic -Wl,--as-needed)
	arm-linux-gnueabi-strip --strip-unneeded "$so"
	exports=$(arm-linux-gnueabi-objdump -T "$so" | awk '$2 == "g" && $4 != "*UND*" { print $NF }' | sort | tr '\n' ' ')
	plug=$(basename "$so" .so | sed 's/^libgst//')
	[ "$exports" = "gst_plugin_${plug}_get_desc gst_plugin_${plug}_register " ] \
		|| { echo "$so: unexpected exports: $exports" >&2; exit 1; }
	echo "built $so ($(wc -c <"$so") bytes), NEEDED:$(arm-linux-gnueabi-readelf -d "$so" | grep NEEDED | grep -oE '\[[^]]+\]' | tr -d '[]' | sed 's/^/ /' | tr -d '\n')"
}
# switches the TV's binaries show (their messages are in them): Dolby Vision, trick play in push
# mode, the DASH secure-path mode, the "commercial" TS properties LG's player sets
plugin isomp4 isomp4 good "isomp4-plugin.c gstisomp4element.c gstrtpxqtdepay.c qtdemux.c qtdemux_types.c
	qtdemux_dump.c qtdemux_lang.c qtdemux_tags.c qtdemux_tree.c qtdemux-webvtt.c gstisoff.c gstqtmux.c
	gstqtmoovrecover.c atoms.c atomsrecovery.c descriptors.c properties.c gstqtmuxmap.c" \
	"gstriff-1.0 gstaudio-1.0 gstbase-1.0 gstvideo-1.0 gstsubtitle-1.0 gstrtp-1.0 gsttag-1.0 gstpbutils-1.0 z" \
	-DDOLBYHDR_SUPPORT -DMP4_PUSHMODE_TRICK -DMPEGDASH_MODE
plugin avi avi good "gstavielement.c gstavi.c gstavimux.c gstavidemux.c gstavisubtitle.c" \
	"gstriff-1.0 gstaudio-1.0 gstbase-1.0 gstvideo-1.0 gsttag-1.0" -DAVI_PUSHMODE_TRICK
plugin mpegtsdemux mpegtsdemux bad "mpegtspacketizer.c mpegtsbase.c mpegtsparse.c tsdemux.c gsttsdemux.c
	pesparse.c" "gstcodecparsers-1.0 gstmpegts-1.0 gsttag-1.0 gstpbutils-1.0 gstaudio-1.0 gstbase-1.0 gstvideo-1.0 dl" \
	-DGST_USE_UNSTABLE_API -DINCLUDE_COMMERCIAL
plugin mpegpsdemux mpegdemux bad "plugin.c gstmpegdemux.c gstpesfilter.c" "gstbase-1.0 gsttag-1.0 gstpbutils-1.0"

# Checks: the features LG's plugins have, and the DTS/TrueHD patches, are in.
check() {
	so=$OUT/$1
	shift
	arm-linux-gnueabi-strings -a "$so" >"$W/strings.txt"
	for s in "$@"; do
		grep -qF "$s" "$W/strings.txt" || { echo "$so: missing string $s" >&2; exit 1; }
	done
}
check libgstisomp4.so qtdemux qtmux mp4mux 3gppmux mj2mux ismlmux qtmoovrecover rtpxqtdepay audio/x-dts
check libgstavi.so avidemux avimux avisubtitle audio/x-dts
check libgstmpegtsdemux.so tsdemux tsparse audio/x-true-hd audio/x-dts streaming-mode
check libgstmpegpsdemux.so mpegpsdemux audio/x-private1-dts
echo "max glibc symbol: $(arm-linux-gnueabi-objdump -T "$OUT"/*.so | grep -oE 'GLIBC_[0-9.]+' | sort -uV | tail -1)"
(cd "$OUT" && sha256sum *.so)
