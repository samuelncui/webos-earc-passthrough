#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Put webos-earc-passthrough's copies of LG's GStreamer components (built from LG's webOS 26 source
# with LG's DTS switch on: the MP4, TS/M2TS, AVI, VOB/MPG and WAV demuxers, the typefinders, the
# audio parsers, the RIFF library, and the HLS/DASH demuxers) in place of LG's, by bind-mounting
# them over LG's files, or take them away again. Plugins (lg/*.so) go over /usr/lib/gstreamer-1.0, libraries
# (lg/lib/*) over /usr/lib, the media framework's plugins (lg/res/*) over its resource directory.
# Nothing on the system partition is written; a reboot without the boot hook also undoes it. The
# registry overlay (gst-overlay.sh) has to be built again afterwards so pipelines see the change.
#   lg-plugins.sh bind | unbind | status
set -u
SRC=/media/developer/earcpass/lg
RES=/usr/palm/resources/com.webos.resource.media-framework.resource/lib/gstreamer-1.0

mounted() { grep -q " $(readlink -f "$1") " /proc/mounts; }

# each copy with the file of LG's it replaces: "copy target" lines
pairs() {
	for f in "$SRC"/*.so; do
		[ -f "$f" ] && echo "$f /usr/lib/gstreamer-1.0/$(basename "$f")"
	done
	for f in "$SRC"/lib/*; do
		[ -f "$f" ] && echo "$f /usr/lib/$(basename "$f")"
	done
	for f in "$SRC"/res/*; do
		[ -f "$f" ] && echo "$f $RES/$(basename "$f")"
	done
}

case "${1:-}" in
bind)
	pairs | while read -r f t; do
		[ -f "$t" ] || { echo "no $t on this TV, $(basename "$f") left out"; continue; }
		mounted "$t" && continue
		mount --bind "$f" "$t" && echo "bound $(basename "$f")"
	done
	;;
unbind)
	# lazily: a pipeline still using a copy keeps it, new ones get LG's file
	pairs | while read -r f t; do
		mounted "$t" || continue
		umount -l "$t" && echo "unbound $(basename "$f")"
	done
	;;
status)
	pairs | while read -r f t; do
		mounted "$t" && echo "bound    $(basename "$f")" || echo "LG's    $(basename "$f")"
	done
	;;
*) sed -n '2,10p' "$0" ;;
esac
