#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Put webos-earc-passthrough's copies of four of LG's GStreamer plugins (built from LG's webOS 26
# source with DTS and TrueHD handed over: MP4, TS/M2TS, AVI, VOB/MPG demuxers) in place of LG's,
# by bind-mounting them over LG's files, or take them away again. Nothing on the system partition
# is written; a reboot without the boot hook also undoes it. The registry overlay
# (gst-overlay.sh) has to be built again afterwards so pipelines see the change.
#   lg-demuxers.sh bind | unbind | status
set -u
SRC=/media/developer/earcpass/lg
DST=/usr/lib/gstreamer-1.0

mounted() { grep -q " $(readlink -f "$1") " /proc/mounts; }

case "${1:-}" in
bind)
	for f in "$SRC"/*.so; do
		[ -f "$f" ] || continue
		t=$DST/$(basename "$f")
		[ -f "$t" ] || { echo "no $t on this TV, $(basename "$f") left out"; continue; }
		mounted "$t" && continue
		mount --bind "$f" "$t" && echo "bound $(basename "$f")"
	done
	;;
unbind)
	for f in "$SRC"/*.so; do
		t=$DST/$(basename "$f")
		mounted "$t" && umount "$t" && echo "unbound $(basename "$f")"
	done
	;;
status)
	for f in "$SRC"/*.so; do
		t=$DST/$(basename "$f")
		mounted "$t" && echo "bound    $(basename "$f")" || echo "LG's    $(basename "$f")"
	done
	;;
*) sed -n '2,9p' "$0" ;;
esac
