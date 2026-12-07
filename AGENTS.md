# Rules for agents working on this repository

The test TV is the owner's LG OLED65G6PSA (an OLED) with an LG S80TR soundbar.

- Keep the TV screen off at all times, also outside tests: OLED panels burn in. After anything that
  can wake it (launching an app, a test playback, an install), check the power state and turn the
  screen off again (`luna://com.webos.service.tvpower/power/turnOffScreen`). Turn it on only when
  the owner says so. `tests/tv-play.sh` keeps it off during a playback and turns it off at the end.
- Run TV tests in the background, one at a time per TV (`tests/tv-play.sh` takes a lock).
- Soundbar volume for tests: 1 without the microphone, 3 with it. Leave it as it is afterwards; the
  owner sets it back.
- Never write ALSA controls on the TV, and read them one at a time, never all at once (a write was
  followed by a DSP crash and a watchdog reset; see FINDINGS.md).
- Do not update the TV's firmware and do not install dts_restore_plus: the copies of LG's demuxer
  plugins are built for firmware 43.21.98 and are bound over LG's files without a firmware check
  (DEVELOPMENT.md, "LG's demuxers").
