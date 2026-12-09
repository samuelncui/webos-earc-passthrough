#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Remove webos-earc-passthrough from a rooted LG webOS TV: LG's own GStreamer components come
# back, and other plugins listed in the shared overlay keep working; the overlay and its boot hook
# are removed only when no plugin directory is left.
set -eu
D=/media/developer/earcpass
B=/var/lib/webosbrew

[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
if [ -f "$D/lg-plugins.sh" ]; then sh "$D/lg-plugins.sh" unbind; fi
rm -f "$B/init.d/20-earcpass"
if [ -f "$B/gst-overlay.dirs" ]; then
	grep -vx "$D/plugins" "$B/gst-overlay.dirs" >"$B/gst-overlay.dirs.tmp" || true
	mv "$B/gst-overlay.dirs.tmp" "$B/gst-overlay.dirs"
fi
[ -f "$B/gst-overlay.sh" ] && sh "$B/gst-overlay.sh" remove
if [ -s "$B/gst-overlay.dirs" ] && grep -qv -e '^#' -e '^[[:space:]]*$' "$B/gst-overlay.dirs"; then
	sh "$B/gst-overlay.sh" install
else
	rm -f "$B/gst-overlay.dirs" "$B/gst-overlay.sh" "$B/init.d/30-gst-overlay"
	echo "no overlay plugins left; overlay and boot hook removed"
fi
rm -rf "$D"
# pre-started idle pipelines still hold the removed plugins: stop them
for p in $(pidof starfish-media-pipeline); do
	n=$(for t in /proc/$p/task/*; do cat "$t/comm" 2>/dev/null; done | grep -vxE 'starfish-media-|tLibSystrim|tFragmentation' | wc -l)
	[ "$n" -eq 0 ] && kill "$p" && echo "stopped idle pipeline $p"
done
echo "webos-earc-passthrough removed; new playbacks use LG's own plugins"
