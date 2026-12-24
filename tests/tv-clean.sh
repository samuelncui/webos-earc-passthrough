#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# tests/tv-clean.sh HOST (or TV_HOST=HOST): remove what the tests leave on the TV once a round of
# tests is done: the test player app, the cached sample, the helpers' files under /tmp and any
# helper still running. The plugin and its settings stay. A digital output that a stopped test left
# behind is restored first (tests/tv-digital.sh, to DIGITAL_RESTORE if set).
set -u
host=${1:-${TV_HOST:?usage: tests/tv-clean.sh HOST, or TV_HOST=HOST tests/tv-clean.sh}}
ssh -n -o BatchMode=yes "root@$host" "[ ! -f /tmp/tvplay-digital ] || sh /tmp/tvplay-digital.sh restore ${DIGITAL_RESTORE:-}" ||
	{ echo "the digital output was not restored: nothing removed" >&2; exit 1; }
ssh -n -o BatchMode=yes "root@$host" '
for f in /tmp/tvplay-screen.pid /tmp/tvplay-syslog.pid /tmp/tvplay-gain.pid; do
	[ -f $f ] && kill $(cat $f) 2>/dev/null
done
f=/tmp/tvclean.$$
luna-send -i luna://com.webos.appInstallService/dev/remove "{\"id\":\"org.earcpass.testplayer\"}" >$f 2>&1 &
p=$!
sleep 3
kill $p 2>/dev/null
grep -q "\"returnValue\":true\|REMOVED\|not installed\|no such" $f && echo "test player removed" || head -c 200 $f
rm -rf $f /tmp/tvplay* /tmp/tv-app.py /tmp/tv-app.ipk
ls -d /media/developer/apps/usr/palm/applications/org.earcpass.testplayer 2>/dev/null &&
	echo "test player still installed" || echo "clean"
'
