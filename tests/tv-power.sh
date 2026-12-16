#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Bring the TV up with SSH and its screen off (against OLED burn-in), put it back into standby as
# its remote's power key does, or restart it:
#   TV_HOST=tv TV_MAC=aa:bb:cc:dd:ee:ff tests/tv-power.sh wake
#   TV_HOST=tv tests/tv-power.sh standby | reboot
# wake works from whatever the TV is doing: off (Wake-on-LAN; needs "Turn on via Wi-Fi" or LAN in the
# TV's settings and wakeonlan here), booting, going into standby, already on, or in Homebrew
# Channel's failsafe mode (a boot after the TV went off while Homebrew Channel's startup ran;
# FINDINGS.md, "Other"), which has no SSH but a root telnet: it then starts the screen guard over
# telnet (tests/tv-telnet.py) and restarts the TV once the failsafe flag is gone. Once SSH answers it
# starts the screen guard (tests/tv-screen-guard.sh; tests/tv-clean.sh stops it). A TV that answers
# for 180 s with neither SSH nor telnet is reported: its screen may be lit and only the owner can
# turn it off then. standby and reboot wait until Homebrew Channel's startup has finished, so that
# they do not cause the failsafe mode themselves; reboot then brings the TV up as wake does.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
cmd=${1:?usage: tv-power.sh wake|standby|reboot}
host=${TV_HOST:?set TV_HOST}
SSHO=(-n -o BatchMode=yes -o ConnectTimeout=3)
log() { echo "$(date +%T) $*"; }
# luna-send -i: its first reply, at most 2 s (it runs until killed)
luna() { ssh "${SSHO[@]}" "root@$host" "f=/tmp/tvpower.\$\$; luna-send -i '$1' '$2' >\$f 2>&1 & p=\$!; i=0; while [ ! -s \$f ] && [ \$i -lt 40 ]; do sleep 0.05; i=\$((i + 1)); done; sleep 0.05; kill \$p 2>/dev/null; sleep 0.1; kill -9 \$p 2>/dev/null; head -c 300 \$f; rm -f \$f"; }
ssh_up() { timeout 2 bash -c "echo >/dev/tcp/$host/22" 2>/dev/null; }
# the TV's own control port (LG's SSAP): open whenever webOS runs, SSH or not
tv_up() { timeout 2 bash -c "echo >/dev/tcp/$host/3001" 2>/dev/null; }
# Homebrew Channel's failsafe telnet (a root shell)
tel_up() { timeout 2 bash -c "echo >/dev/tcp/$host/23" 2>/dev/null; }
tel() { python3 -I "$HERE/tv-telnet.py" "$host" "$1"; }
# failsafe mode: screen off, wait until the failsafe flag is gone (the failsafe branch clears it about
# 15 s in; a reboot before that fails safe again), reboot
rescue() {
	log "Homebrew Channel's failsafe mode (telnet, no SSH): screen off, then a reboot"
	# the screen guard (the home screen lights the screen again while this boot starts), copied in
	# chunks: the telnet shell takes lines of about 500 characters, not 1000
	local b o
	b=$(base64 -w0 "$HERE/tv-screen-guard.sh")
	tel ': >/tmp/tvplay-screen.b64' >/dev/null
	for ((o = 0; o < ${#b}; o += 400)); do tel "printf %s ${b:o:400} >>/tmp/tvplay-screen.b64" >/dev/null || break; done
	tel 'base64 -d </tmp/tvplay-screen.b64 >/tmp/tvplay-screen.sh && rm -f /tmp/tvplay-screen.b64 && { sh /tmp/tvplay-screen.sh </dev/null >/dev/null 2>&1 & echo $! >/tmp/tvplay-screen.pid; }' >/dev/null ||
		log "could not start the screen guard over telnet"
	sleep 1
	log "power: $(tel 'f=/tmp/tvr.$$; luna-send -i luna://com.webos.service.tvpower/power/getPowerState "{}" >$f 2>&1 & p=$!; sleep 1; kill $p; head -c 100 $f; rm -f $f')"
	log "foreground app: $(tel 'f=/tmp/tvr.$$; luna-send -i luna://com.webos.applicationManager/getForegroundAppInfo "{}" >$f 2>&1 & p=$!; sleep 1; kill $p; grep -o "\"appId\": *\"[^\"]*\"" $f; rm -f $f')"
	if ! tel 'i=0; while [ -e /var/luna/preferences/webosbrew_failsafe ] && [ $i -lt 60 ]; do sleep 1; i=$((i + 1)); done; [ ! -e /var/luna/preferences/webosbrew_failsafe ]'; then
		log "the failsafe flag is still set after 60 s: not rebooting"
		return 1
	fi
	tel 'f=/tmp/tvr.$$; luna-send -i luna://com.webos.service.sleep/shutdown/machineReboot "{\"reason\":\"remoteKey\"}" >$f 2>&1 & p=$!; sleep 1; kill $p; rm -f $f' >/dev/null
	log "reboot requested"
}

# the screen guard, from now on (tests/tv-screen-guard.sh): screen off at each change to lit
guard() {
	for _ in $(seq 20); do
		scp -q -o BatchMode=yes -o ConnectTimeout=3 "$HERE/tv-screen-guard.sh" "root@$host:/tmp/tvplay-screen.sh" &&
			ssh "${SSHO[@]}" "root@$host" 'kill $(cat /tmp/tvplay-screen.pid 2>/dev/null) 2>/dev/null; sh /tmp/tvplay-screen.sh </dev/null >/dev/null 2>&1 & echo $! >/tmp/tvplay-screen.pid' &&
			{ log "screen guard started"; return 0; }
		sleep 1
	done
	log "could not start the screen guard"
	return 1
}
# until Homebrew Channel's startup has finished: switched off or restarted before, the TV boots next
# time in its failsafe mode (no SSH, no boot hooks)
startup_done() {
	for i in $(seq 60); do
		ssh "${SSHO[@]}" "root@$host" '[ ! -e /var/luna/preferences/webosbrew_failsafe ]' && return 0
		((i == 1)) && log "Homebrew Channel's startup still runs: waiting"
		sleep 2
	done
	log "Homebrew Channel's failsafe flag is still set after 120 s"
	return 1
}
# until SSH answers, whatever the TV is doing: off (wake it), booting, going into standby, or in
# Homebrew Channel's failsafe mode (rescue it); a TV that answers for 180 s with neither SSH nor
# telnet is reported
up() {
	local mac=${TV_MAC:-} dev bcast t0 answering= rescued= sent=
	dev=$(ip -4 route get "$host" | grep -oE 'dev [^ ]+' | cut -d' ' -f2)
	bcast=$(ip -4 addr show dev "$dev" | grep -oE 'brd [0-9.]+' | head -1 | cut -d' ' -f2)
	send() { [[ -n $mac ]] && { wakeonlan -i "$bcast" "$mac" >/dev/null; wakeonlan -i "$host" "$mac" >/dev/null; }; }
	t0=$SECONDS
	until ssh_up; do
		if ((SECONDS - t0 > 600)); then log "no SSH after 600 s"; return 1; fi
		if [[ -z $rescued ]] && tel_up; then
			rescue || return 1
			rescued=1
			answering=
			sleep 10
		elif tv_up || ping -c 1 -W 1 "$host" >/dev/null 2>&1; then
			# booting, or going into standby (it answers for about 15 s), or on without SSH
			[[ -n $answering ]] || { answering=$SECONDS; log "the TV answers, without SSH yet"; }
			if ((SECONDS - answering > 180)); then
				log "the TV answers but has had neither SSH nor telnet for 180 s: its screen may be lit; ask the owner to turn it off"
				return 1
			fi
			sleep 2
		else
			answering=
			if [[ -z $mac ]]; then log "the TV does not answer (set TV_MAC to wake it)"; return 1; fi
			if [[ -z $sent ]] || ((SECONDS - sent >= 10)); then
				send
				[[ -n $sent ]] || log "wake sent"
				sent=$SECONDS
			fi
			sleep 0.5
		fi
	done
	log "SSH answers"
	guard
	for _ in $(seq 30); do
		s=$(luna luna://com.webos.service.tvpower/power/getPowerState '{}')
		grep -q 'Screen Off' <<<"$s" && break
		sleep 2
	done
	log "power: $s"
	log "power on reason: $(luna luna://com.webos.service.tvpower/power/getPowerOnReason '{}')"
	# LG's media service and the plugin's boot hooks need a moment after SSH. With the overlay
	# disabled (/var/lib/webosbrew/gst-overlay.disabled) its boot hook never logs "boot hook done",
	# so there is nothing to wait for.
	for _ in $(seq 60); do
		ssh "${SSHO[@]}" "root@$host" '[ -e /var/lib/webosbrew/gst-overlay.disabled ] || grep -q "boot hook done" /tmp/gst-overlay-boot.log 2>/dev/null' && break
		sleep 2
	done
	log "uptime $(ssh "${SSHO[@]}" "root@$host" 'cut -d" " -f1 /proc/uptime') s; $(ssh "${SSHO[@]}" "root@$host" 'tail -n 1 /tmp/gst-overlay-boot.log 2>/dev/null')"
}

case $cmd in
wake)
	up || exit 1
	;;
reboot)
	ssh_up || { log "no SSH: wake it first"; exit 1; }
	startup_done || exit 1
	log "reboot: $(luna luna://com.webos.service.sleep/shutdown/machineReboot '{"reason":"remoteKey"}')"
	for _ in $(seq 60); do ssh_up || break; sleep 1; done
	up || exit 1
	;;
standby)
	ssh_up || { log "not on"; exit 0; }
	startup_done || exit 1
	ssh "${SSHO[@]}" "root@$host" 'kill $(cat /tmp/tvplay-screen.pid 2>/dev/null) 2>/dev/null; rm -f /tmp/tvplay-screen.pid'
	log "$(luna luna://com.webos.service.tvpower/power/powerOff '{"reason":"remoteKey"}')"
	for _ in $(seq 30); do ssh_up || break; sleep 2; done
	if ssh_up; then log "SSH still answers"; exit 1; fi
	# how long the TV takes to stop answering ping and its control port
	t0=$SECONDS
	while tv_up || ping -c 1 -W 1 "$host" >/dev/null 2>&1; do
		((SECONDS - t0 > 180)) && { log "standby; still answering ping or port 3001 after 180 s"; exit 0; }
		sleep 2
	done
	log "standby; ping and port 3001 silent after $((SECONDS - t0)) s"
	;;
*)
	echo "usage: tv-power.sh wake|standby|reboot" >&2
	exit 2
	;;
esac
