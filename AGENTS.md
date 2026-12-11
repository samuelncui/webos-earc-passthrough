# Rules for agents working on this repository

The test TV is the owner's LG OLED65G6PSA (an OLED) with an LG S80TR soundbar.

- The local test environment (addresses, the TV's MAC, which microphone, how the TV is woken and
  put back into standby, the owner's other projects on the TV) is in `.local/` (ignored by Git):
  read `.local/README.md` and `set -a; . .local/env; set +a` before TV work. Put such details
  there, never in tracked files.
- The TV may be woken remotely for tests (`tests/tv-power.sh wake`, the owner said so on
  2026-12-10); put it back into standby afterwards (`tests/tv-power.sh standby`) when it was in
  standby before.
- Keep the TV screen off at all times, also outside tests: OLED panels burn in. After anything that
  can wake it (launching an app, a test playback, an install), check the power state and turn the
  screen off again (`luna://com.webos.service.tvpower/power/turnOffScreen`). Turn it on only when
  the owner says so. `tests/tv-play.sh` keeps it off during a playback and turns it off at the end.
- Run TV tests in the background, one at a time per TV (`tests/tv-play.sh` takes a lock).
- When a round of TV tests is done, remove what testing put on the TV: `tests/tv-clean.sh` removes
  the test player app, the cached sample and the helpers' files and processes; delete any other
  probe or temporary file you put there too (the owner asked for it, 2026-12-09). The tests
  install the app again when they need it.
- Rebooting the TV is allowed when testing needs it (the owner said so, 2026-12-07), for example
  when its media service no longer plays anything; find out why it got there before going on, and
  turn the screen off as soon as SSH answers after the boot.
- Soundbar volume for tests: 1 without a microphone, 5 with one, the TV's own included (the owner
  said so, 2026-12-08). Leave it as it is afterwards; the owner sets it back.
- The soundbar stays in its Standard sound mode (not AI Sound Pro, which adapts to the content and
  makes recordings of the same playback differ), the owner said so on 2026-12-09; set it so if it is
  not.
- Judge a playback by the microphone check (`MIC_REC`, `tests/mic.py`: the expected track heard,
  no raised noise floor), not by the format the soundbar shows, which can be right while the sound
  is noise. Without the microphone, report that the sound was not checked.
- Never write ALSA controls on the TV, and read them one at a time, never all at once (a write was
  followed by a DSP crash and a watchdog reset; see FINDINGS.md).
- Do not update the TV's firmware and do not install dts_restore_plus: the copies of LG's GStreamer
  components are built for firmware 43.21.98 and are bound over LG's files without a firmware check
  (DEVELOPMENT.md, "LG's GStreamer components").
