#!/bin/sh
# SPDX-License-Identifier: LGPL-2.1-or-later
# gst-overlay.sh: make LG's media pipelines load extra GStreamer plugins on a
# rooted webOS TV, without writing to any system partition.
#
# It builds a copy of LG's media plugin registry in /tmp that also scans the
# plugin directories listed in $DIRS (one per line), checks that no stock
# feature was lost, and bind-mounts it over LG's registry. Pipelines started
# afterwards use it. A reboot or "remove" undoes it.
#
# Several projects can share it (each adds its plugin directory to $DIRS), so
# that one of them does not replace another's registry.
# Derived from tv/lghd.sh of https://github.com/File48/webos-lghd (LGPL-2.1-or-later).
#
#   gst-overlay.sh build     build /tmp registry, verify nothing lost
#   gst-overlay.sh install   build if needed and bind-mount it
#   gst-overlay.sh remove    drop the bind-mount (LG's registry is untouched)
#   gst-overlay.sh status
set -u
DIRS=${GST_OVERLAY_DIRS:-/var/lib/webosbrew/gst-overlay.dirs}
ORIG=/mnt/flash/data/gst_1_0_registry.arm.bin
NEW=/tmp/gst-overlay-registry.arm.bin
FAILLOG=/var/lib/webosbrew/gst-overlay-failures.log   # on flash: kept across boots
[ -e /usr/lib/libsystrim.so.3 ] && export LD_PRELOAD=/usr/lib/libsystrim.so.3
# one run at a time (the boot hook and an installer may overlap)
exec 8>/tmp/gst-overlay.lock
flock 8

# LG's own plugin path: read it from a media pipeline process if one runs.
lg_path() {
	for p in $(pidof starfish-media-pipeline 2>/dev/null); do
		v=$(tr '\0' '\n' <"/proc/$p/environ" 2>/dev/null | sed -n 's/^GST_PLUGIN_PATH_1_0=//p')
		[ -n "$v" ] && { echo "$v"; return; }
	done
	echo "/usr/lib/gstreamer-1.0:/mnt/lg/res/lglib/gstreamer-1.0:/usr/palm/resources/com.webos.resource.media-framework.resource/lib/gstreamer-1.0"
}

extra_path() {
	[ -r "$DIRS" ] || return 0
	grep -v -e '^#' -e '^[[:space:]]*$' "$DIRS" | while read -r d; do [ -d "$d" ] && printf '%s:' "$d"; done
}

# "plugin:feature" lines of a registry
feats() {
	GST_REGISTRY_1_0=$1 GST_REGISTRY_UPDATE=no GST_PLUGIN_PATH_1_0=$2 \
		gst-inspect-1.0 2>/dev/null | grep -E '^[a-z0-9_]+: ' | sed 's/: */:/' | cut -d: -f1,2 | sort
}

ORIG_REAL=$(readlink -f "$ORIG")
mounted() { grep -q " $ORIG_REAL " /proc/mounts; }

build() {
	base=$(lg_path)
	extra=$(extra_path)
	extra=${extra%:}
	[ -n "$extra" ] || { echo "no plugin directories in $DIRS"; return 1; }
	command -v gst-inspect-1.0 >/dev/null || { echo "no gst-inspect-1.0 on this TV"; return 1; }
	mounted && { echo "registry already bind-mounted; run remove first"; return 1; }
	tmp=$NEW.$$   # built under its own name, renamed once checked
	cp "$ORIG" "$tmp" || return 1
	echo "== scanning $extra"
	GST_REGISTRY_1_0=$tmp GST_REGISTRY_UPDATE=yes GST_PLUGIN_PATH_1_0=$base:$extra gst-inspect-1.0 >/dev/null 2>&1
	feats "$ORIG" "$base" >/tmp/gst-overlay.orig
	feats "$tmp" "$base:$extra" >/tmp/gst-overlay.new
	lost=$(grep -vxFf /tmp/gst-overlay.new /tmp/gst-overlay.orig)
	added=$(grep -vxFf /tmp/gst-overlay.orig /tmp/gst-overlay.new | tr '\n' ' ')
	echo "== features: stock=$(wc -l </tmp/gst-overlay.orig) overlay=$(wc -l </tmp/gst-overlay.new)"
	echo "added: $added"
	if [ "$(wc -l </tmp/gst-overlay.orig)" -le 20 ]; then
		echo "FAIL: could not read the stock feature list"; rm -f "$tmp"; return 1
	fi
	if [ -n "$lost" ]; then
		echo "FAIL: features lost compared with LG's registry:"; echo "$lost"; rm -f "$tmp"; return 1
	fi
	[ -n "$added" ] || { echo "FAIL: no plugin was added"; rm -f "$tmp"; return 1; }
	mv "$tmp" "$NEW" || return 1
	echo "OK: $NEW ready (nothing lost)"
}

case "${1:-}" in
build) build ;;
install)
	mounted && { echo "already installed"; exit 0; }
	[ -f "$NEW" ] || build || exit 1
	if ! mount --bind "$NEW" "$ORIG"; then
		[ -f "$NEW" ] && echo "mount failed with $NEW in place" || echo "mount failed: $NEW is gone"
		{
			echo "== $(date '+%F %T'), uptime $(cut -d' ' -f1 /proc/uptime)s: mount of $NEW failed"
			ls -la --full-time /tmp/gst-overlay* 2>&1
			grep -E 'gst_1_0_registry| /tmp ' /proc/mounts
			ps -eo pid,ppid,args | grep -E '[g]st-overlay|[g]st-inspect|[i]nit.d'
		} >>"$FAILLOG" 2>&1
		exit 1
	fi
	echo "installed: new playbacks use it (undo: $0 remove)"
	;;
remove)
	if mounted; then umount "$ORIG" && echo "registry bind-mount removed"; else echo "not installed"; fi
	rm -f "$NEW"
	;;
status)
	mounted && echo "INSTALLED (bind-mounted)" || echo "not installed"
	echo "plugin directories:"; extra_path | tr ':' '\n' | sed '/^$/d; s/^/  /'
	;;
*) sed -n '2,20p' "$0" ;;
esac
