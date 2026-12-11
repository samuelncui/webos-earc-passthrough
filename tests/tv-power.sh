#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Turn the TV on from standby with Wake-on-LAN and its screen off as soon as SSH answers (the TV is
# an OLED), or put it back into standby as its remote's power key does.
#   TV_HOST=tv TV_MAC=aa:bb:cc:dd:ee:ff tests/tv-power.sh wake
#   TV_HOST=tv tests/tv-power.sh standby
# wake needs "Turn on via Wi-Fi" (or LAN) in the TV's settings and wakeonlan on this machine; it
# leaves the screen guard of tests/tv-play.sh running (tests/tv-clean.sh stops it).
set -uo pipefail
cmd=${1:?usage: tv-power.sh wake|standby}
host=${TV_HOST:?set TV_HOST}
SSHO=(-n -o BatchMode=yes -o ConnectTimeout=3)
log() { echo "$(date +%T) $*"; }
# luna-send -i: its first reply, at most 2 s (it runs until killed)
luna() { ssh "${SSHO[@]}" "root@$host" "f=/tmp/tvpower.\$\$; luna-send -i '$1' '$2' >\$f 2>&1 & p=\$!; i=0; while [ ! -s \$f ] && [ \$i -lt 40 ]; do sleep 0.05; i=\$((i + 1)); done; sleep 0.05; kill \$p 2>/dev/null; sleep 0.1; kill -9 \$p 2>/dev/null; head -c 300 \$f; rm -f \$f"; }
ssh_up() { timeout 2 bash -c "echo >/dev/tcp/$host/22" 2>/dev/null; }

case $cmd in
wake)
	mac=${TV_MAC:?set TV_MAC}
	if ssh_up; then
		log "already on: $(luna luna://com.webos.service.tvpower/power/getPowerState '{}')"
		exit 0
	fi
	# broadcast and directed: a Wi-Fi TV in standby may take either
	dev=$(ip -4 route get "$host" | grep -oE 'dev [^ ]+' | cut -d' ' -f2)
	bcast=$(ip -4 addr show dev "$dev" | grep -oE 'brd [0-9.]+' | head -1 | cut -d' ' -f2)
	send() { wakeonlan -i "$bcast" "$mac" >/dev/null; wakeonlan -i "$host" "$mac" >/dev/null; }
	send
	log "wake sent"
	last=$SECONDS
	until ssh_up; do
		((SECONDS > 300)) && { log "no SSH after 300 s"; exit 1; }
		((SECONDS - last >= 10)) && { send; last=$SECONDS; }
		sleep 0.5
	done
	log "SSH answers"
	# the same guard as tests/tv-play.sh: screen off whenever the TV is Active
	guard='kill $(cat /tmp/tvplay-screen.pid 2>/dev/null) 2>/dev/null; (p=; trap "kill -9 \$p 2>/dev/null; exit" TERM; while :; do f=/tmp/tvplay-ps; luna-send -i luna://com.webos.service.tvpower/power/getPowerState "{}" >$f 2>&1 & p=$!; sleep 0.5; kill $p 2>/dev/null; sleep 0.1; kill -9 $p 2>/dev/null; if grep -q "\"Active\"" $f; then luna-send -i luna://com.webos.service.tvpower/power/turnOffScreen "{}" >/dev/null 2>&1 & p=$!; sleep 0.5; kill $p 2>/dev/null; sleep 0.1; kill -9 $p 2>/dev/null; fi; sleep 0.1; done) >/dev/null 2>&1 </dev/null & echo $! >/tmp/tvplay-screen.pid'
	for _ in $(seq 20); do ssh "${SSHO[@]}" "root@$host" "$guard" && { log "screen guard started"; break; }; sleep 1; done
	for _ in $(seq 30); do
		s=$(luna luna://com.webos.service.tvpower/power/getPowerState '{}')
		grep -q 'Screen Off' <<<"$s" && break
		sleep 2
	done
	log "power: $s"
	log "power on reason: $(luna luna://com.webos.service.tvpower/power/getPowerOnReason '{}')"
	# LG's media service and the plugin's boot hooks need a moment after SSH
	for _ in $(seq 60); do
		ssh "${SSHO[@]}" "root@$host" 'grep -q "boot hook done" /tmp/gst-overlay-boot.log 2>/dev/null' && break
		sleep 2
	done
	log "uptime $(ssh "${SSHO[@]}" "root@$host" 'cut -d" " -f1 /proc/uptime') s; $(ssh "${SSHO[@]}" "root@$host" 'tail -n 1 /tmp/gst-overlay-boot.log 2>/dev/null')"
	;;
standby)
	ssh_up || { log "not on"; exit 0; }
	ssh "${SSHO[@]}" "root@$host" 'kill $(cat /tmp/tvplay-screen.pid 2>/dev/null) 2>/dev/null; rm -f /tmp/tvplay-screen.pid /tmp/tvplay-ps'
	log "$(luna luna://com.webos.service.tvpower/power/powerOff '{"reason":"remoteKey"}')"
	for _ in $(seq 30); do ssh_up || break; sleep 2; done
	ssh_up && log "SSH still answers" || log "standby"
	;;
*)
	echo "usage: tv-power.sh wake|standby" >&2
	exit 2
	;;
esac
