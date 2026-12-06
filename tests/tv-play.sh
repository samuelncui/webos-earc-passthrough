#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# On-TV check: play SAMPLE in the test player app (tests/player, driven by tests/tv-app.py: an
# app window with an HTML5 video element, as media apps play) through the TV's own media pipeline,
# with sound output OUT (default external_arc) and digital output OUT_DIGITAL (default
# passThrough), screen off; then print the eARC state, the audio service's codec reports and the
# plugin log. TVPLAY_STEPS="wait:8,pause:3,play:5,seek:20000,wait:6" pauses and seeks.
# With MIC_LEVEL=path/to/mic-level.py and an ALSA capture device MIC (default plughw:0,0) next to
# the speakers, it also records the playback and checks that the clip was heard. With
# SOUNDBAR=host (an LG network soundbar) it prints the input format the soundbar reports, and
# with SOUNDBAR_VOL=n it plays at that soundbar volume and restores the old one afterwards.
#   TV_HOST=tv tests/tv-play.sh SAMPLE.mkv [SECONDS]
# Restores the sound output, digital output and volume afterwards.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
sample=${1:?usage: tv-play.sh SAMPLE.mkv [SECONDS]}
secs=${2:-15}
host=${TV_HOST:?set TV_HOST}
out=${OUT:-external_arc}
dig=${OUT_DIGITAL:-passThrough}
mic=${MIC:-plughw:0,0}
# one test at a time per TV: a second run waits for the first
exec 9>"/tmp/tv-play-$host.lock"
flock 9
tv() { ssh -o BatchMode=yes "root@$host" "$@"; }
luna() { tv "f=/tmp/tvplay.\$\$; luna-send -i '$1' '$2' >\$f 2>&1 & p=\$!; sleep 1.5; kill \$p 2>/dev/null; head -c 400 \$f; rm -f \$f"; }
log() { echo "$(date +%T) $*"; }

prev=$(luna luna://com.webos.settingsservice/getSystemSettings '{"category":"sound","keys":["soundOutput","soundOutputDigital"]}')
p_out=$(grep -o '"soundOutput":"[^"]*"' <<<"$prev" | cut -d'"' -f4)
p_dig=$(grep -o '"soundOutputDigital":"[^"]*"' <<<"$prev" | cut -d'"' -f4)
[[ -n $p_out && -n $p_dig ]] || { echo "could not read the sound settings: $prev" >&2; exit 1; }
sb_vol=
# the soundbar volume is set and restored with the TV's output in place and settled: switching
# between TV speakers + soundbar and soundbar only changes the soundbar's volume too
restore() {
	luna luna://com.webos.service.apiadapter/audio/changeSoundOutput "{\"output\":\"$p_out\"}" >/dev/null
	luna luna://com.webos.settingsservice/setSystemSettings "{\"category\":\"sound\",\"settings\":{\"soundOutputDigital\":\"$p_dig\"}}" >/dev/null
	log "restored $p_out / $p_dig"
	if [[ -n $sb_vol ]]; then
		sleep 4
		python3 -I "$HERE/soundbar.py" "$SOUNDBAR" --volume "$sb_vol" >/dev/null &&
			log "soundbar volume back to $sb_vol" || log "WARNING: soundbar volume not restored to $sb_vol"
	fi
}
trap restore EXIT
if [[ -n ${SOUNDBAR:-} && -n ${SOUNDBAR_VOL:-} ]]; then
	sb_vol=$(python3 -I "$HERE/soundbar.py" "$SOUNDBAR" --volume)
fi
luna luna://com.webos.service.apiadapter/audio/changeSoundOutput "{\"output\":\"$out\"}" >/dev/null
luna luna://com.webos.settingsservice/setSystemSettings "{\"category\":\"sound\",\"settings\":{\"soundOutputDigital\":\"$dig\"}}" >/dev/null
log "sound output $out, digital $dig (was $p_out / $p_dig)"
if [[ -n $sb_vol ]]; then
	sleep 4
	python3 -I "$HERE/soundbar.py" "$SOUNDBAR" --volume "$SOUNDBAR_VOL" >/dev/null
	log "soundbar volume $SOUNDBAR_VOL (was $sb_vol)"
fi

ext=${sample##*.}
tv "rm -f /tmp/tvplay-sample.*"
scp -q -o BatchMode=yes "$sample" "root@$host:/tmp/tvplay-sample.$ext"
scp -q -o BatchMode=yes "$HERE/tv-app.py" "root@$host:/tmp/"
tv "rm -rf /tmp/tvplay-player"
scp -q -r -o BatchMode=yes "$HERE/player" "root@$host:/tmp/tvplay-player"
tv ': >/tmp/earcpass.log'
# the test needs no picture: keep the screen off (it stays off; any remote key turns it on)
luna luna://com.webos.service.tvpower/power/turnOffScreen '{}' >/dev/null
sleep 2

rec=
if [[ -n ${MIC_LEVEL:-} ]]; then
	wav=$(mktemp --suffix=.wav)
	timeout $((secs + 40)) ffmpeg -hide_banner -nostats -loglevel error -f alsa -sample_rate 48000 -channels 2 \
		-i "$mic" -t $((secs + 10)) -c:a pcm_s24le -y "$wav" &
	rec=$!
	sleep 1
fi
sb=
if [[ -n ${SOUNDBAR:-} ]]; then
	python3 -I "$HERE/soundbar.py" "$SOUNDBAR" --watch $((secs + 15)) &
	sb=$!
fi
# the system log during the playback (it rotates quickly), for the audio service's codec reports
tv 'kill $(cat /tmp/tvplay-syslog.pid 2>/dev/null) 2>/dev/null; tail -F -n 0 /var/log/messages >/tmp/tvplay-syslog 2>/dev/null </dev/null & echo $! >/tmp/tvplay-syslog.pid'
tv "TVPLAY_STEPS=${TVPLAY_STEPS:-} python3 /tmp/tv-app.py /tmp/tvplay-player /tmp/tvplay-sample.$ext $secs" | sed 's/^/player: /' &
player=$!
sleep 8
tv 'v=$(amixer -c 0 cget name="Sndout EARC Outputtype" | sed -n "s/.*: values=//p"); echo "eARC during playback: $v"
echo "--- sample rate converters during playback:"
for i in /proc/aaudio/instances/*; do t=$(readlink $i); case $t in *srcbin*) echo "$(basename $i) -> $t: $(ls $i | tr "\n" " ")"; for f in $i/*; do [ -f "$f" ] && echo "    $(basename $f): $(head -c 200 "$f" 2>/dev/null | tr "\n" " ")"; done;; esac; done
echo "--- audio service connections during playback:"
f=/tmp/tvplay-umi; luna-send -i luna://com.webos.service.audio/UMI/getStatus "{}" >$f 2>&1 & p=$!; sleep 1.2; kill $p 2>/dev/null; head -c 1500 $f; echo; rm -f $f'
wait "$player" || true
[[ -n $sb ]] && wait "$sb" || true
tv 'v=$(amixer -c 0 cget name="Sndout EARC Outputtype" | sed -n "s/.*: values=//p"); echo "eARC after stop: $v"'
echo "--- the audio service's input codec and eARC output codec (audiooutputd NL_SOUND):"
tv 'kill $(cat /tmp/tvplay-syslog.pid) 2>/dev/null; grep -a "NL_SOUND\|NL_MEDIA_INFO" /tmp/tvplay-syslog | sed "s/.*\(NL_[A-Z_]*\) /\1 /"' || true
echo "--- /tmp/earcpass.log"
tv 'cat /tmp/earcpass.log'
if [[ -n $rec ]]; then
	wait "$rec" || true
	ref=$(mktemp)
	ffmpeg -v error -y -i "$sample" -ac 6 -f s16le -ar 48000 "$ref"
	read -r level match < <(python3 -I "$MIC_LEVEL" "$ref" "$wav" $((secs / 2)) $((secs - 2)))
	echo "--- microphone: level $level dBFS, match with the clip $match (heard if > 0.15)"
	rm -f "$ref" "$wav"
fi
