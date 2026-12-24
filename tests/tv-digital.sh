#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Runs on the TV during tests: the only place that writes LG's Digital Sound Output, for the input
# "media", which apps play on. tests/tv-play.sh copies it to /tmp/tvplay-digital.sh.
#   tv-digital.sh set auto|pcm|passThrough [again]   nothing when the tests last wrote that mode
#                                                    (again: written all the same)
#   tv-digital.sh restore [MODE]                     MODE, or without one the reading from before the
#                                                    first write; nothing when no test wrote it
# What the tests wrote is kept in a file, because the TV's own reading does not say which mode is
# in effect (FINDINGS.md, "Other"). For the same reason pass restore a MODE where it is known.
state=/tmp/tvplay-digital # line 1: the reading before the first write, line 2: the mode last written
url=luna://com.webos.settingsservice
# luna-send -i: its first reply, at most 2 s (it runs until killed)
luna() {
	f=/tmp/tvplay-luna.$$
	luna-send -i "$1" "$2" >$f 2>&1 &
	p=$!
	i=0
	while [ ! -s $f ] && [ $i -lt 40 ]; do sleep 0.05; i=$((i + 1)); done
	sleep 0.05
	kill -9 $p 2>/dev/null
	head -c 400 $f
	rm -f $f
}
write() {
	reply=$(luna $url/setSystemSettings "{\"category\":\"sound\",\"dimension\":{\"audioInput\":\"media\"},\"settings\":{\"soundOutputDigital\":\"$1\"}}")
	case $reply in
	*'"returnValue":true'*) ;;
	*) echo "digital output not set to $1: ${reply:-no reply}" >&2; return 1 ;;
	esac
}
case $1 in
set)
	[ "$(sed -n 2p $state 2>/dev/null)" = "$2" ] && [ -z "${3:-}" ] && exit 0
	before=$(sed -n 1p $state 2>/dev/null)
	[ -n "$before" ] || before=$(luna $url/getSystemSettings '{"category":"sound","keys":["soundOutputDigital"],"dimension":{"audioInput":"media"}}' |
		sed -n 's/.*"soundOutputDigital":"\([^"]*\)".*/\1/p')
	[ -n "$before" ] || { echo "could not read the digital output" >&2; exit 1; }
	# the reading before the write, so that a test stopped here is restored too; the mode after it, so
	# that a write that failed is tried again
	echo "$before" >$state
	write "$2" && echo "$2" >>$state
	;;
restore)
	[ -f $state ] || exit 0
	mode=${2:-$(sed -n 1p $state)}
	write "$mode" && rm -f $state && echo "digital output back to $mode"
	;;
*) echo "usage: tv-digital.sh set MODE [again] | restore [MODE]" >&2; exit 2 ;;
esac
