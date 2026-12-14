#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Put webos-earc-passthrough's copies of LG's GStreamer components (built from LG's webOS 26 source
# with LG's DTS switch on: the MP4, TS/M2TS, AVI, VOB/MPG and WAV demuxers, the typefinders, the
# audio parsers, the RIFF library, and the HLS/DASH demuxers) in place of LG's, by bind-mounting
# them over LG's files, or take them away again. Plugins (lg/*.so) go over /usr/lib/gstreamer-1.0, libraries
# (lg/lib/*) over /usr/lib, the media framework's plugins (lg/res/*) over its resource directory.
# Nothing on the system partition is written; a reboot without the boot hook also undoes it. The
# registry overlay (gst-overlay.sh) has to be built again afterwards so pipelines see the change.
# The copies are built for one firmware: lg/stock.sha256 holds the SHA-256 of each of LG's files they
# replace, as that firmware has them. verify compares LG's files on this TV with it (as they are under
# any bind mount, in a private mount namespace), and bind binds nothing unless they all match, so a
# firmware update or another TV leaves LG's own files in place.
#   lg-plugins.sh verify | bind | unbind | status       (EARCPASS_LG=dir: the copies elsewhere)
set -u
SRC=${EARCPASS_LG:-/media/developer/earcpass/lg}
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

# LG's files on this TV against lg/stock.sha256; prints each mismatch, fails on any
verify() {
	[ -f "$SRC/stock.sha256" ] || { echo "no $SRC/stock.sha256: cannot tell which firmware the copies are for"; return 1; }
	targets=$(pairs | while read -r f t; do echo "$t"; done)
	[ -n "$targets" ] || { echo "no copies in $SRC"; return 1; }
	# under any bind mount of ours, without touching the mounts everyone else sees
	have=$(unshare -m --propagation private sh -c 'for t in "$@"; do umount "$t" 2>/dev/null; done; sha256sum "$@" 2>/dev/null' sh $targets)
	bad=0
	for t in $targets; do
		want=$(awk -v t="$t" '$2 == t {print $1}' "$SRC/stock.sha256")
		got=$(echo "$have" | awk -v t="$t" '$2 == t {print $1}')
		if [ -z "$want" ]; then echo "$t: not in stock.sha256"; bad=1
		elif [ "$got" != "$want" ]; then echo "$t: ${got:-missing}, the copies are for ${want}"; bad=1; fi
	done
	[ $bad = 0 ] && echo "LG's files match the firmware the copies are for"
	return $bad
}

case "${1:-}" in
verify)
	verify
	;;
bind)
	verify || { echo "LG's files differ from the firmware the copies were built for: nothing bound"; exit 1; }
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
