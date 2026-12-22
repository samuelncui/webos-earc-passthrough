#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Runs on the TV during tests (against OLED burn-in): turns the screen off whenever the TV reports
# it lit. It subscribes to the power service's state and acts on each change, so it does nothing
# between changes. tests/tv-play.sh and tests/tv-power.sh copy it to /tmp/tvplay-screen.sh and start
# it, its pid in /tmp/tvplay-screen.pid; killing that pid stops it (tests/tv-clean.sh does).
fifo=/tmp/tvplay-screen.fifo
rm -f "$fifo"
mkfifo "$fifo" || exit 1
# luna-send -i prints each reply of the subscription as a line (-n 1 prints nothing without a
# terminal)
luna-send -i luna://com.webos.service.tvpower/power/getPowerState '{"subscribe":true}' >"$fifo" 2>/dev/null &
sub=$!
trap 'kill $sub 2>/dev/null; rm -f "$fifo"; exit 0' TERM INT HUP
while read -r line; do
	case $line in
	*'"state": "Active"'* | *'"state":"Active"'*)
		# its reply comes at once; luna-send -i then waits until killed
		luna-send -i luna://com.webos.service.tvpower/power/turnOffScreen '{}' >/dev/null 2>&1 &
		p=$!
		sleep 0.5
		kill $p 2>/dev/null
		;;
	esac
done <"$fifo"
kill $sub 2>/dev/null
rm -f "$fifo"
