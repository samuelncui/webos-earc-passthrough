#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# On-TV check: play SAMPLE in the test player app (tests/player, driven by tests/tv-app.py: an
# app window with an HTML5 video element, as media apps play) through the TV's own media pipeline,
# with sound output OUT (default external_arc) and, only if OUT_DIGITAL names one (auto, pcm,
# passThrough), that digital output, screen off; then print the eARC state, the audio service's
# codec reports and the plugin log. TVPLAY_STEPS="wait:8,pause:3,play:5,seek:20000,wait:6" pauses and seeks; with
# TVPLAY_PAUSED=1 the file is only loaded until a play step, as while a player buffers.
# With MIC_REC=out.wav it also records the room with an ALSA capture device MIC (default
# plughw:0,0) next to the speakers, with MIC=tv the TV's built-in microphone or with MIC=tvmix the
# TV mixer's capture tap (decoded sound only, digitally; TV_CAPTURE=CARD,DEVICE names the TV's
# capture device instead of finding it), and finds with
# tests/mic.py when which audio track of SAMPLE was heard (out.json). GAINS=1 also records the
# DSP's gain modules during the playback. With SOUNDBAR=host (an LG network soundbar) it prints
# the input format the soundbar reports, and with SOUNDBAR_VOL=n it sets that soundbar volume first
# (and leaves it). A directory as SAMPLE is an HLS or DASH stream (its index.m3u8 or index.mpd and
# segments).
#   TV_HOST=tv tests/tv-play.sh SAMPLE.mkv [SECONDS]
# Restores the sound output and digital output afterwards if it changed them, the digital output to
# DIGITAL_RESTORE or else to its reading from before (not with TVPLAY_KEEP=1: a series of runs,
# whose caller puts them back at its end; tests/tv-digital.sh). One SSH connection
# serves the whole run, the last sample stays on the TV for the next run, and LG's sound output and
# the soundbar's volume are changed only when they differ, the digital output only when the tests did
# not write the same mode last: most of a run is the playback itself.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
sample=${1:?usage: tv-play.sh SAMPLE.mkv [SECONDS]}
secs=${2:-15}
host=${TV_HOST:?set TV_HOST}
out=${OUT:-external_arc}
dig=${OUT_DIGITAL:-}
mic=${MIC:-plughw:0,0}
# one test at a time per TV: a second run waits for the first
exec 9>"/tmp/tv-play-$host.lock"
flock 9
SSHO=(-o BatchMode=yes -o ControlMaster=auto -o "ControlPath=/tmp/tv-play-ssh-$host" -o ControlPersist=30)
# (not the lock: the connection's master outlives a command)
tv() { ssh "${SSHO[@]}" "root@$host" "$@" 9>&-; }
# luna-send -i: its first reply, at most 2 s (it runs until killed, and may ignore SIGTERM)
luna() { tv "f=/tmp/tvplay.\$\$; luna-send -i '$1' '$2' >\$f 2>&1 & p=\$!; i=0; while [ ! -s \$f ] && [ \$i -lt 40 ]; do sleep 0.05; i=\$((i + 1)); done; sleep 0.05; kill \$p 2>/dev/null; sleep 0.1; kill -9 \$p 2>/dev/null; head -c 400 \$f; rm -f \$f"; }
log() { echo "$(date +%T) $*"; }

prev=$(luna luna://com.webos.settingsservice/getSystemSettings '{"category":"sound","keys":["soundOutput"]}')
p_out=$(grep -o '"soundOutput":"[^"]*"' <<<"$prev" | cut -d'"' -f4)
[[ -n $p_out ]] || { echo "could not read the sound settings: $prev" >&2; exit 1; }
screen_guard=
digital_ready=
restore() {
	# not after each run of a series (TVPLAY_KEEP=1): its caller puts them back at its end
	local now c_out
	# stopped during the playback: its next step must not change a setting after this
	if [[ -n ${player:-} ]] && kill -0 "$player" 2>/dev/null; then
		tv 'kill $(cat /tmp/tvplay-app.pid) 2>/dev/null' || true
		luna luna://com.webos.applicationManager/closeByAppId '{"id":"org.earcpass.testplayer"}' >/dev/null || true
	fi
	if [[ -z ${TVPLAY_KEEP:-} ]]; then
		if [[ -n $digital_ready ]]; then
			tv "sh /tmp/tvplay-digital.sh restore ${DIGITAL_RESTORE:-}" || log "WARNING: the digital output was not restored"
		fi
		now=$(luna luna://com.webos.settingsservice/getSystemSettings '{"category":"sound","keys":["soundOutput"]}')
		c_out=$(grep -o '"soundOutput":"[^"]*"' <<<"$now" | cut -d'"' -f4) || true
		if [[ $c_out != "$p_out" ]]; then
			luna luna://com.webos.service.apiadapter/audio/changeSoundOutput "{\"output\":\"$p_out\"}" >/dev/null
			log "restored $p_out"
		fi
	fi
	if [[ -n $screen_guard ]]; then
		tv 'kill $(cat /tmp/tvplay-screen.pid 2>/dev/null) 2>/dev/null; rm -f /tmp/tvplay-screen.pid'
	fi
	luna luna://com.webos.service.tvpower/power/turnOffScreen '{}' >/dev/null
	log "screen off"
	tv 'kill $(cat /tmp/tvplay-syslog.pid 2>/dev/null) 2>/dev/null; rm -rf /tmp/tvplay-player /tmp/tvplay-syslog /tmp/tvplay-syslog.pid /tmp/tvplay-app.pid /tmp/tv-app.py /tmp/tv-app.ipk' || true
	# the shared connection stays for the next run of a series (it closes 30 s after its last use)
	[[ -n ${TVPLAY_KEEP:-} ]] || ssh "${SSHO[@]}" -O exit "root@$host" 2>/dev/null 9>&- || true
}
trap restore EXIT
trap 'exit 130' INT TERM   # stopped from outside: still put the settings back
# TVPLAY_REAPPLY=1: set them even when they are already so (that resets the TV's audio output)
if [[ $p_out != "$out" || -n ${TVPLAY_REAPPLY:-} ]]; then
	luna luna://com.webos.service.apiadapter/audio/changeSoundOutput "{\"output\":\"$out\"}" >/dev/null
fi
scp -q "${SSHO[@]}" "$HERE/tv-digital.sh" "root@$host:/tmp/tvplay-digital.sh" 9>&-
digital_ready=1
if [[ -n $dig ]]; then
	tv "sh /tmp/tvplay-digital.sh set $dig ${TVPLAY_REAPPLY:+again}"
fi
log "sound output $out (was $p_out), digital ${dig:-as it is}"
# the soundbar volume, when it differs; a change of the TV's output changes the soundbar's volume
# too, so it is set once that has settled
# the soundbar's Standard sound mode (AI Sound Pro adapts to the content: recordings would differ)
if [[ -n ${SOUNDBAR:-} ]]; then
	python3 -I "$HERE/soundbar.py" "$SOUNDBAR" --eq 0 >/dev/null || log "WARNING: soundbar not in Standard mode"
fi
if [[ -n ${SOUNDBAR:-} && -n ${SOUNDBAR_VOL:-} ]]; then
	[[ $p_out != "$out" ]] && sleep 4
	sb_vol=$(python3 -I "$HERE/soundbar.py" "$SOUNDBAR" --volume)
	if [[ $sb_vol != "$SOUNDBAR_VOL" ]]; then
		python3 -I "$HERE/soundbar.py" "$SOUNDBAR" --volume "$SOUNDBAR_VOL" >/dev/null
		log "soundbar volume $SOUNDBAR_VOL (was $sb_vol)"
	fi
fi

ext=${sample##*.}
[[ -d $sample ]] && ext=hls
# the sample, unless the TV still has it from the run before (one sample only: /tmp is RAM)
key=$(find "$sample" -type f -printf '%P %s %T@\n' | sort | md5sum | cut -c1-12)
if ! tv "[ -f /tmp/tvplay-sample.key ] && [ \"\$(cat /tmp/tvplay-sample.key)\" = $key ]"; then
	tv "rm -rf /tmp/tvplay-sample.*"
	scp -q -r "${SSHO[@]}" "$sample" "root@$host:/tmp/tvplay-sample.$ext" 9>&-
	tv "echo $key >/tmp/tvplay-sample.key"
fi
scp -q "${SSHO[@]}" "$HERE/tv-app.py" "root@$host:/tmp/" 9>&-
tv "rm -rf /tmp/tvplay-player"
scp -q -r "${SSHO[@]}" "$HERE/player" "root@$host:/tmp/tvplay-player" 9>&-
tv ': >/tmp/earcpass.log'
# Keep the screen off for the whole test (an OLED can burn in; launching the player turns it on),
# and off afterwards (see restore). tests/tv-screen-guard.sh turns it off at each change to lit.
scp -q "${SSHO[@]}" "$HERE/tv-screen-guard.sh" "root@$host:/tmp/tvplay-screen.sh" 9>&-
tv 'kill $(cat /tmp/tvplay-screen.pid 2>/dev/null) 2>/dev/null; sh /tmp/tvplay-screen.sh </dev/null >/dev/null 2>&1 & echo $! >/tmp/tvplay-screen.pid'
screen_guard=1
sleep 0.2

rec=
if [[ -n ${MIC_REC:-} && ($mic == tv || $mic == tvmix) ]]; then
	# the TV's built-in microphone, or with MIC=tvmix the TV mixer's capture tap (the decoded
	# sound as the mixer has it, digitally): TV_CAPTURE=CARD,DEVICE, or else the one capture
	# device of that name in the TV's /proc/asound/pcm. A boot hook may keep the microphone from
	# LG's services with /dev/null bind-mounted over its node: undone here only in the
	# recording's own mount namespace.
	name="WoV PDM Mic"
	[[ $mic == tvmix ]] && name=MixerCapture
	capture=${TV_CAPTURE:-}
	if [[ -z $capture ]]; then
		# card,device of each match (several do not pass the check below)
		found=$(tv "sed -n 's/^\([0-9]*\)-\([0-9]*\): $name .*capture.*/\1,\2/p' /proc/asound/pcm")
		[[ $found =~ ^[0-9]+,[0-9]+$ ]] ||
			{ echo "not one capture device named $name on the TV: set TV_CAPTURE=CARD,DEVICE" >&2; exit 1; }
		capture="$((10#${found%,*})),$((10#${found#*,}))"
	fi
fi
if [[ -n ${MIC_REC:-} ]]; then
	echo "mic recording from $(date +%s.%3N)"
	if [[ $mic == tv || $mic == tvmix ]]; then
		# Its own SSH connection, not the shared one: a recording left in a shared session blocks
		# on its output and keeps the device busy. Its pid (the same through the execs) stops it
		# with the playback: the device is free for the next run at once.
		timeout $((secs + 40)) ssh -n -o BatchMode=yes "root@$host" "echo \$\$ >/tmp/tvplay-mic.pid; exec unshare -m \
			--propagation private sh -c 'umount /dev/snd/pcmC${capture%,*}D${capture#*,}c 2>/dev/null; exec arecord -q -D hw:$capture -f S32_LE \
			-r 48000 -c 2 -d $((secs + 30)) -t wav'" >"$MIC_REC" 9>&- &
	else
		timeout $((secs + 40)) ffmpeg -hide_banner -nostats -loglevel error -f alsa -sample_rate 48000 -channels 2 \
			-i "$mic" -t $((secs + 10)) -c:a pcm_s24le -y "$MIC_REC" &
	fi
	rec=$!
	sleep 0.5
fi
sb=
if [[ -n ${SOUNDBAR:-} ]]; then
	python3 -I "$HERE/soundbar.py" "$SOUNDBAR" --watch $((secs + 15)) &
	sb=$!
fi
# GAINS=1: the DSP's gain modules every 0.5 s (only changes are printed at the end)
if [[ -n ${GAINS:-} ]]; then
	tv 'kill $(cat /tmp/tvplay-gain.pid 2>/dev/null) 2>/dev/null; (echo "clock $(date +%s) $(cut -d" " -f1 /proc/uptime)"; while :; do t=$(cut -d" " -f1 /proc/uptime); for i in /proc/aaudio/instances/*; do case $(readlink $i) in */gain/*) echo "$t $(basename $i) $(tr " " "\n" <$i/prop | grep -E "^(gain|current-gain|fade-gain|final-gain|target-gain|channel|mute-input|mute-output)=" | sed "s/(int)//; s/(bool)//" | tr "\n" " ")";; esac; done; sleep 0.5; done) >/tmp/tvplay-gain 2>/dev/null </dev/null & echo $! >/tmp/tvplay-gain.pid'
fi
# the system log during the playback (it rotates quickly), for the audio service's codec reports
tv 'kill $(cat /tmp/tvplay-syslog.pid 2>/dev/null) 2>/dev/null; tail -F -n 0 /var/log/messages >/tmp/tvplay-syslog 2>/dev/null </dev/null & echo $! >/tmp/tvplay-syslog.pid'
echo "player from $(date +%s.%3N)"
tv "echo \$\$ >/tmp/tvplay-app.pid; export TVPLAY_STEPS=${TVPLAY_STEPS:-} TVPLAY_PAUSED=${TVPLAY_PAUSED:-}; exec python3 /tmp/tv-app.py /tmp/tvplay-player /tmp/tvplay-sample.$ext $secs" | sed 's/^/player: /' &
player=$!
sleep 8
tv 'v=$(amixer -c 0 cget name="Sndout EARC Outputtype" | sed -n "s/.*: values=//p"); echo "eARC during playback: $v"
echo "--- media pipeline libraries in use (pid, threads: demuxers, earcpass, LG decoders):"
for p in $(pidof starfish-media-pipeline); do l=$(grep -oE "libgst[a-z0-9_]*(earc|demux|matroska|isomp4|audiodec)[a-z0-9_]*\.so" /proc/$p/maps | sort -u | tr "\n" " "); [ -n "$l" ] && echo "$p, $(ls /proc/$p/task | wc -l): $l"; done
echo "--- LG components:"; sh /media/developer/earcpass/lg-plugins.sh status 2>/dev/null || echo none
echo "--- audio service connections during playback:"
f=/tmp/tvplay-umi; luna-send -i luna://com.webos.service.audio/UMI/getStatus "{}" >$f 2>&1 & p=$!; sleep 1.2; kill $p 2>/dev/null; sleep 0.2; kill -9 $p 2>/dev/null; head -c 1500 $f; echo; rm -f $f'
wait "$player" || true
# the microphone a moment longer (the room after the stop), then no longer
[[ -n $rec ]] && sleep 1
[[ -n $sb ]] && { kill "$sb" 2>/dev/null; wait "$sb" || true; }
if [[ -n $rec ]]; then
	[[ $mic == tv || $mic == tvmix ]] && tv 'p=$(cat /tmp/tvplay-mic.pid 2>/dev/null); [ -n "$p" ] && { kill -INT $p; sleep 0.5; kill -9 $p; } 2>/dev/null; rm -f /tmp/tvplay-mic.pid'
	kill -INT "$rec" 2>/dev/null || true   # (gone already when the TV's recording ended)
fi
tv 'v=$(amixer -c 0 cget name="Sndout EARC Outputtype" | sed -n "s/.*: values=//p"); echo "eARC after stop: $v"
echo "--- the audio service'"'"'s input codec and eARC output codec (audiooutputd NL_SOUND):"
kill $(cat /tmp/tvplay-syslog.pid) 2>/dev/null; grep -a "NL_SOUND\|NL_MEDIA_INFO" /tmp/tvplay-syslog | sed "s/.*\(NL_[A-Z_]*\) /\1 /"' || true
if [[ -n ${GAINS:-} ]]; then
	echo "--- DSP gain modules during playback (TV uptime s, instance, values; 8388608 = 0 dB), changes only:"
	tv 'kill $(cat /tmp/tvplay-gain.pid) 2>/dev/null; awk "/^clock/ {print; next} {v = \$0; sub(/^[^ ]+ [^ ]+ /, \"\", v); if (last[\$2] != v) {print; last[\$2] = v}}" /tmp/tvplay-gain; rm -f /tmp/tvplay-gain /tmp/tvplay-gain.pid'
fi
echo "--- /tmp/earcpass.log"
tv 'cat /tmp/earcpass.log'
if [[ -n $rec ]]; then
	wait "$rec" || true
fi
# TVPLAY_MIC_CHECK=0: the caller checks the recording itself (tests/suite.py, with the phases)
if [[ -n $rec && ${TVPLAY_MIC_CHECK:-1} != 0 ]]; then
	# each audio track of the sample as a reference (one that does not decode stays empty)
	refs=()
	src=$sample
	for f in "$sample"/index.m3u8 "$sample"/index.mpd; do
		if [[ -e $f ]]; then src=$f; fi
	done
	n=$(ffprobe -v error -select_streams a -show_entries stream=index -of csv=p=0 "$src" | wc -l)
	cache=$HERE/../build/tv-play-refs   # on disk: they are large
	mkdir -p "$cache"
	for ((i = 0; i < n; i++)); do
		refs+=("$cache/$key.$i.raw")
		[[ -e ${refs[i]} ]] || ffmpeg -v error -y -i "$src" -map "0:a:$i" -ac 6 -ar 48000 -f s16le "${refs[i]}" 2>/dev/null ||
			: >"${refs[i]}"
	done
	echo "--- microphone: $(python3 -I "$HERE/mic.py" "$MIC_REC" "${refs[@]}")"
fi
